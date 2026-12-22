----------------------------- MODULE FrameCopies -----------------------------
\* Who may write, read and free the copies of the draw list a window hands to the GPU.
\*
\* `FrameCopies` in ui_host_darwin/native/darwin_gpu.c: a counting semaphore and a busy flag
\* for each copy, a reference held by the window and one by each frame until its completion
\* handler ran. A handler is called from another thread, in any order and at any time after
\* its frame was committed, and so also after its window was closed and the next one opened.
\*
\* ui_host_linux/native/linux_gpu.c has a fence for each slot instead, and waits until the
\* device is idle before it closes: WaitsToClose. There the "handler" is the fence itself.
\*
\* Taken for granted: a store to a flag, a signal and a change of a count are each one step
\* that all threads see in one order, the GPU reads a copy only between commit and completion,
\* and it completes every frame. Not here: memory ordering, a failing allocation, textures.
EXTENDS Naturals, FiniteSets

CONSTANTS
    Copies, NoCopy,
    Windows,        \* how many are opened, one after the other
    MaxFrames,      \* over all windows
    WaitsToClose,
    Fault           \* "None", or the one rule this run breaks

VARIABLES
    window,         \* the one that is open, or was last
    open,
    pc, mine,       \* the window's thread, and the copy it holds
    n,              \* frames begun
    idle,           \* window -> the semaphore
    busy,           \* window -> the flags that are set
    refs, freed,    \* window -> references, and whether the copies are gone
    text,           \* window -> copy -> the frame whose draw list it has
    out             \* frames that were committed: [w, c, n, at]

vars == <<window, open, pc, mine, n, idle, busy, refs, freed, text, out>>

W == 1 .. Windows
Total == Cardinality(Copies)

Init ==
    /\ window = 1 /\ open = TRUE /\ pc = "rest" /\ mine = NoCopy /\ n = 0
    /\ idle = [w \in W |-> Total] /\ busy = [w \in W |-> {}]
    /\ refs = [w \in W |-> 1] /\ freed = [w \in W |-> FALSE]
    /\ text = [w \in W |-> [c \in Copies |-> 0]]
    /\ out = {}

\* dispatch_semaphore_wait
Wait ==
    /\ pc = "rest" /\ open /\ n < MaxFrames
    /\ Fault = "NoWait" \/ idle[window] > 0
    /\ idle' = IF Fault = "NoWait" THEN idle ELSE [idle EXCEPT ![window] = @ - 1]
    /\ n' = n + 1 /\ pc' = "find"
    /\ UNCHANGED <<window, open, mine, busy, refs, freed, text, out>>

\* The loop over atomic_exchange, which ends at a flag that was clear.
Find(c) ==
    /\ pc = "find"
    /\ Fault = "NoWait" \/ c \notin busy[window]
    /\ busy' = [busy EXCEPT ![window] = @ \cup {c}]
    /\ mine' = c /\ pc' = "write"
    /\ UNCHANGED <<window, open, n, idle, refs, freed, text, out>>

Write ==
    /\ pc = "write"
    /\ text' = [text EXCEPT ![window][mine] = n]
    /\ pc' = "ready"
    /\ UNCHANGED <<window, open, mine, n, idle, busy, refs, freed, out>>

\* The window has no drawable to give: the copy goes back unused.
NotShown ==
    /\ pc = "ready"
    /\ busy' = [busy EXCEPT ![window] = @ \ {mine}]
    /\ pc' = "back"
    /\ UNCHANGED <<window, open, mine, n, idle, refs, freed, text, out>>

GiveBack ==
    /\ pc = "back"
    /\ idle' = [idle EXCEPT ![window] = @ + 1]
    /\ mine' = NoCopy /\ pc' = "rest"
    /\ UNCHANGED <<window, open, n, busy, refs, freed, text, out>>

Commit ==
    /\ pc = "ready"
    /\ refs' = IF Fault = "NoHold" THEN refs ELSE [refs EXCEPT ![window] = @ + 1]
    /\ out' = out \cup {[w |-> window, c |-> mine, n |-> n, at |-> "gpu"]}
    /\ mine' = NoCopy /\ pc' = "rest"
    /\ UNCHANGED <<window, open, n, idle, busy, freed, text>>

Drop(w) ==
    /\ refs' = [refs EXCEPT ![w] = @ - 1]
    /\ freed' = [freed EXCEPT ![w] = refs[w] = 1]

Close ==
    /\ pc = "rest" /\ open
    /\ WaitsToClose => \A f \in out : f.w # window
    /\ open' = FALSE
    /\ Drop(window)
    /\ UNCHANGED <<window, pc, mine, n, idle, busy, text, out>>

Open ==
    /\ ~open /\ window < Windows
    /\ window' = window + 1 /\ open' = TRUE
    /\ UNCHANGED <<pc, mine, n, idle, busy, refs, freed, text, out>>

Step(f, at) == out' = (out \ {f}) \cup {[f EXCEPT !.at = at]}

\* The GPU has read the copy for the last time.
Complete(f) ==
    /\ f.at = "gpu"
    /\ Step(f, "clear")
    /\ UNCHANGED <<window, open, pc, mine, n, idle, busy, refs, freed, text>>

Clear(f) ==
    /\ f.at = IF Fault = "SignalFirst" THEN "signal" ELSE "clear"
    /\ busy' = [busy EXCEPT ![f.w] = @ \ {f.c}]
    /\ Step(f, IF Fault = "SignalFirst" THEN "drop" ELSE "signal")
    /\ UNCHANGED <<window, open, pc, mine, n, idle, refs, freed, text>>

Signal(f) ==
    /\ f.at = IF Fault = "SignalFirst" THEN "clear" ELSE "signal"
    /\ idle' = [idle EXCEPT ![f.w] = @ + 1]
    /\ Step(f, IF Fault = "SignalFirst" THEN "signal" ELSE "drop")
    /\ UNCHANGED <<window, open, pc, mine, n, busy, refs, freed, text>>

Release(f) ==
    /\ f.at = "drop"
    /\ out' = out \ {f}
    /\ IF Fault = "NoHold" THEN UNCHANGED <<refs, freed>> ELSE Drop(f.w)
    /\ UNCHANGED <<window, open, pc, mine, n, idle, busy, text>>

Handler == \E f \in out : Complete(f) \/ Clear(f) \/ Signal(f) \/ Release(f)
Thread == Wait \/ (\E c \in Copies : Find(c)) \/ Write \/ NotShown \/ GiveBack \/ Commit

Next == Thread \/ Close \/ Open \/ Handler

\* Every step a thread has begun goes on, and every frame completes. Nobody has to draw, close
\* or open.
Fair ==
    /\ WF_vars(\E c \in Copies : Find(c)) /\ WF_vars(Write)
    /\ WF_vars(NotShown \/ Commit) /\ WF_vars(GiveBack)
    /\ \A w \in W, c \in Copies, k \in 1 .. MaxFrames, at \in {"gpu", "clear", "signal", "drop"} :
        LET f == [w |-> w, c |-> c, n |-> k, at |-> at]
        IN  WF_vars(f \in out /\ (Complete(f) \/ Clear(f) \/ Signal(f) \/ Release(f)))

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ Fair

-----------------------------------------------------------------------------
\* The GPU reads the draw list its frame was committed with.
ReadsItsOwn == \A f \in out : f.at = "gpu" => text[f.w][f.c] = f.n

\* No thread touches copies that were freed, and the open window has its own.
NothingFreedIsUsed ==
    /\ \A f \in out : ~freed[f.w]
    /\ open => ~freed[window]

\* A thread let through by the semaphore finds a copy at once instead of spinning.
AlwaysOneToFind == pc = "find" => busy[window] # Copies

\* libdispatch stops the process when a semaphore goes away below the count it began with.
FreedWhole == \A w \in W : freed[w] => idle[w] = Total /\ busy[w] = {}

EveryFrameLetsGo == \A k \in 1 .. MaxFrames : (\E f \in out : f.n = k) ~> (\A f \in out : f.n # k)
EveryClosedWindowIsFreed == \A w \in W : (w < window \/ (w = window /\ ~open)) ~> freed[w]
DrawingGoesOn == pc # "rest" ~> pc = "rest"

\* Reached, or the bounds are too small to say anything: a handler of a closed window runs while
\* the next one draws.
NeverLate == ~(\E f \in out : f.w < window /\ f.at = "clear" /\ pc = "write")
=============================================================================
