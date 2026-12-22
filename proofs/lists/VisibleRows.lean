/-
  The rows a list builds around those on screen: `paged` in `ui_widgets/vlist.hirsel`, which
  `vlist.window` and `vrows.window` both use.

  `paged` below is copied by hand from the Hirsel function, operation by operation, with every
  operation checked at 64 bits as Hirsel checks it: `hirsel lean extract` has no `-` or `*` yet.
  `every_row_on_screen_is_built` in `ui_widgets/data_tests.hirsel` holds the compiled function to
  the statement of `covers`.
-/

def fits (n : Nat) : Option Nat := if n < 2 ^ 64 then some n else none
def minus (a b : Nat) : Option Nat := if b ≤ a then some (a - b) else none
def over (a b : Nat) : Option Nat := if b = 0 then none else some (a / b)

def pageOf (overscan : Nat) : Nat := if overscan > 0 then overscan else 1

/-- `none` is a stop by a checked operation. -/
def paged (first last overscan count : Nat) : Option (Nat × Nat) := do
  let page := pageOf overscan
  let source ← fits ((← over first page) * page)
  let start ← if source > overscan then minus source overscan else some 0
  let stop ← fits ((← fits ((← fits ((← over last page) + 1)) * page)) + overscan)
  return (start, if stop < count then stop else count)

/-- What holds of the rows `start ..< stop` built for `first ..= last` on screen. -/
structure Covers (first last overscan count start stop : Nat) : Prop where
  /-- Every row on screen that the list has is built. -/
  shown : ∀ row, first ≤ row → row ≤ last → row < count → start ≤ row ∧ row < stop
  /-- So are `overscan` rows before the first one, or all there are. -/
  above : start + overscan ≤ first ∨ start = 0
  /-- And `overscan` rows after the last one, or all there are. -/
  below : last + overscan < stop ∨ stop = count
  /-- No row is built that the list does not have. -/
  within : stop ≤ count
  /-- However long the list is, no more than two pages and the overscan are built besides. -/
  few : stop ≤ start + (last - first) + 2 * pageOf overscan + 2 * overscan

theorem pageOf_pos (overscan : Nat) : 0 < pageOf overscan := by
  unfold pageOf; split <;> omega

/-- `paged` stops only for rows within three pages of the end of the 64-bit numbers. -/
theorem covers (first last overscan count : Nat) (order : first ≤ last)
    (room : last + pageOf overscan + overscan < 2 ^ 64) :
    ∃ start stop, paged first last overscan count = some (start, stop) ∧
      Covers first last overscan count start stop := by
  have page := pageOf_pos overscan
  have firstLow := Nat.div_mul_le_self first (pageOf overscan)
  have firstHigh := Nat.lt_div_mul_add (a := first) page
  have lastLow := Nat.div_mul_le_self last (pageOf overscan)
  have lastHigh := Nat.lt_div_mul_add (a := last) page
  have next := Nat.succ_mul (last / pageOf overscan) (pageOf overscan)
  have quotient := Nat.div_le_self last (pageOf overscan)
  simp only [Nat.succ_eq_add_one] at next
  refine ⟨first / pageOf overscan * pageOf overscan - overscan,
    if (last / pageOf overscan + 1) * pageOf overscan + overscan < count
      then (last / pageOf overscan + 1) * pageOf overscan + overscan else count, ?_, ?_⟩
  · have a : first / pageOf overscan * pageOf overscan < 2 ^ 64 := by omega
    have b : last / pageOf overscan + 1 < 2 ^ 64 := by omega
    have c : (last / pageOf overscan + 1) * pageOf overscan < 2 ^ 64 := by omega
    have d : (last / pageOf overscan + 1) * pageOf overscan + overscan < 2 ^ 64 := by omega
    have e : pageOf overscan ≠ 0 := by omega
    by_cases h : first / pageOf overscan * pageOf overscan > overscan
    · simp [paged, over, fits, minus, a, b, c, d, e, h, Nat.le_of_lt h]
    · simp [paged, over, fits, a, b, c, d, e, h]
      omega
  · constructor
    · intro row _ _ _
      split <;> omega
    · omega
    · split <;> omega
    · split <;> omega
    · split <;> omega

#print axioms covers
