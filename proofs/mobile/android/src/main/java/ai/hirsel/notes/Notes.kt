package ai.hirsel.notes

import android.app.Activity
import android.graphics.*
import android.os.Bundle
import android.os.Debug
import android.text.Editable
import android.text.TextWatcher
import android.util.Log
import android.view.*
import android.widget.*
import android.window.OnBackInvokedDispatcher
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Executors
import kotlin.math.*

class Notes : Activity(), SurfaceHolder.Callback {
    companion object {
        init { System.loadLibrary("notes") }
        val worker = Executors.newSingleThreadExecutor()
    }

    private external fun openSurface(surface: Surface): Long
    private external fun closeSurface(ptr: Long)
    private external fun drawFrame(ptr: Long, bitmap: Bitmap): Boolean
    private external fun turn(path: String, input: ByteArray): ByteArray?

    private lateinit var screen: SurfaceView
    private lateinit var editor: EditText
    private lateinit var panel: FrameLayout
    private lateinit var scroller: OverScroller
    private lateinit var details: View
    private lateinit var gestures: GestureDetector
    private val rows = mutableListOf<View>()
    private var frame: Bitmap? = null
    private var device = 0L
    private var titles = listOf<String>()
    private var pending: ByteArray? = null
    private var busy = false
    private var active = false
    private var offset = 0
    private var showingDetails = false
    private var queued = false
    private var peak = 0L
    private var cpu = 0L
    private var frames = 0L
    private val density get() = resources.displayMetrics.density
    private fun px(v: Int) = (v * density).roundToInt()
    private fun maxOffset() = max(0, px(154 + 52 * titles.size + 100) - screen.height)
    private val ink = Color.rgb(26,48,44)
    private val teal = Color.rgb(13,93,84)
    private val paper = Color.rgb(250,249,244)

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        scroller = OverScroller(this)
        panel = FrameLayout(this)
        panel.setBackgroundColor(paper)
        panel.setOnApplyWindowInsetsListener { view, windowInsets ->
            val area = windowInsets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
            view.setPadding(area.left,area.top,area.right,area.bottom)
            windowInsets
        }
        screen = SurfaceView(this)
        screen.holder.addCallback(this)
        screen.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        panel.addView(screen)
        val prefs = getPreferences(MODE_PRIVATE)
        editor = EditText(this).apply {
            hint = "Name your first note"
            contentDescription = "First note title"
            isSingleLine = true
            setText(prefs.getString("draft",""))
            val hintColor = currentHintTextColor
            setTextColor(Color.TRANSPARENT)
            setHintTextColor(Color.TRANSPARENT)
            setOnFocusChangeListener { _,editing ->
                if (editing) scroller.forceFinished(true)
                setTextColor(if (editing) ink else Color.TRANSPARENT)
                setHintTextColor(if (editing) hintColor else Color.TRANSPARENT)
                setBackgroundColor(if (editing) Color.WHITE else Color.TRANSPARENT)
                schedule()
            }
            setPadding(px(12),0,px(12),0)
            setBackgroundColor(Color.TRANSPARENT)
            filters = arrayOf(android.text.InputFilter.LengthFilter(512))
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
                override fun afterTextChanged(s: Editable) {
                    prefs.edit().putString("draft",s.toString()).apply()
                    pending = s.toString().toByteArray()
                    submit()
                }
            })
        }
        val entry = FrameLayout.LayoutParams(-1,px(44))
        entry.setMargins(px(24),px(60),px(24),0)
        panel.addView(editor,entry)
        repeat(200) { i ->
            val node = View(this)
            node.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_YES
            node.visibility = View.INVISIBLE
            rows.add(node)
            panel.addView(node,FrameLayout.LayoutParams(-1,px(52)))
        }
        details = Button(this).apply {
            background = null
            stateListAnimator = null
            contentDescription = "Notebook details"
            setOnClickListener {
                showingDetails = !showingDetails
                contentDescription = if (showingDetails) "Close details" else "Notebook details"
                if (showingDetails) announceForAccessibility("200 entries. First entry: " + titles.firstOrNull())
                schedule()
            }
        }
        panel.addView(details,FrameLayout.LayoutParams(px(222),px(56),Gravity.CENTER_HORIZONTAL or Gravity.BOTTOM).apply {
            bottomMargin = px(12)
        })
        gestures = GestureDetector(this,object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent): Boolean {
                scroller.forceFinished(true)
                return true
            }
            override fun onScroll(e1: MotionEvent?, e2: MotionEvent, dx: Float, dy: Float): Boolean {
                if (editor.hasFocus()) {
                    editor.clearFocus()
                    window.insetsController?.hide(WindowInsets.Type.ime())
                }
                offset = (offset + dy.roundToInt()).coerceIn(0,maxOffset())
                schedule()
                return true
            }
            override fun onFling(e1: MotionEvent?, e2: MotionEvent, vx: Float, vy: Float): Boolean {
                scroller.fling(0,offset,0,-vy.toInt(),0,0,0,maxOffset())
                peak = 0
                cpu = 0
                frames = 0
                schedule()
                return true
            }
        })
        screen.setOnTouchListener { _,e -> gestures.onTouchEvent(e) }
        onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT) {
            when {
                showingDetails -> details.performClick()
                editor.hasFocus() -> editor.clearFocus()
                offset > 0 -> { scroller.forceFinished(true); offset=0; schedule() }
                else -> finish()
            }
        }
        offset = state?.getInt("scroll") ?: 0
        setContentView(panel)
        window.insetsController?.setSystemBarsAppearance(
            WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS,
            WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS)
        pending = editor.text.toString().toByteArray()
    }

    private fun submit() {
        if (busy || !active) return
        val input = pending ?: return
        pending = null
        busy = true
        val directory = cacheDir.resolve("notes").apply { mkdirs() }.absolutePath
        worker.execute {
            val raw = turn(directory,input)
            val snapshot = raw?.let {
                val data = ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN)
                List(200) {
                    val count = data.int
                    require(count in 0..data.remaining())
                    String(ByteArray(count).also { data.get(it) }, Charsets.UTF_8)
                }.also { require(!data.hasRemaining()) }
            }
            runOnUiThread {
                busy = false
                if (!isDestroyed && snapshot != null && pending == null) {
                    titles = snapshot
                    rows.forEachIndexed { i,v -> v.contentDescription = titles[i] }
                    schedule()
                }
                submit()
            }
        }
    }

    override fun onSaveInstanceState(out: Bundle) {
        out.putInt("scroll",offset)
        super.onSaveInstanceState(out)
    }
    override fun onResume() { super.onResume(); active=true; submit(); schedule() }
    override fun onPause() { active=false; scroller.forceFinished(true); super.onPause() }
    override fun surfaceCreated(holder: SurfaceHolder) {}
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        closeSurface(device)
        device = openSurface(holder.surface)
        check(device!=0L) { "Vulkan surface unavailable" }
        frame = Bitmap.createBitmap(width,height,Bitmap.Config.ARGB_8888)
        schedule()
    }
    override fun surfaceDestroyed(holder: SurfaceHolder) {
        closeSurface(device)
        device=0
        frame=null
    }

    private fun schedule() {
        if (queued || !active || device==0L) return
        queued=true
        screen.postOnAnimation {
            queued=false
            if (active && device!=0L) render()
        }
    }
    private val pen = Paint(Paint.ANTI_ALIAS_FLAG)
    private fun render() {
        val bitmap = frame ?: return
        val start = Debug.threadCpuTimeNanos()
        val fling = scroller.computeScrollOffset()
        if (fling) offset = scroller.currY
        if (titles.isNotEmpty()) offset = offset.coerceIn(0,maxOffset())
        val canvas = Canvas(bitmap)
        canvas.drawColor(paper)
        canvas.scale(density,density)
        val width = bitmap.width/density
        val height = bitmap.height/density
        fun label(text: String, x: Float, y: Float, size: Float, color: Int, bold: Boolean=false) {
            pen.textSize=size
            pen.color=color
            pen.typeface=if (bold) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
            canvas.drawText(text,x,y,pen)
        }
        canvas.save()
        val dy=offset/density
        canvas.translate(0f,-dy)
        editor.translationY=-offset.toFloat()
        label("Field notes",24f,43f,34f,ink,true)
        if (!editor.hasFocus()) {
            pen.color=Color.WHITE
            canvas.drawRect(24f,60f,width-24,104f,pen)
            canvas.save()
            canvas.clipRect(36f,60f,width-36,104f)
            if (editor.text.isEmpty()) label(editor.hint.toString(),36f,88f,17f,Color.DKGRAY)
            else label(editor.text.toString(),36f,88f,17f,ink)
            canvas.restore()
        }
        label("NOTEBOOK    /    200 ENTRIES",26f,130f,12f,teal,true)
        rows.forEachIndexed { i,node ->
            val y=154f+i*52
            if (i<titles.size && y+52>=dy && y<dy+height) {
                node.translationY=(y-dy)*density
                node.visibility=View.VISIBLE
                pen.color=Color.rgb(218,222,215)
                canvas.drawRect(24f,y,width-24,y+1,pen)
                label((i+1).toString().padStart(3,'0'),26f,y+32,13f,teal,true)
                label(titles[i],76f,y+33,18f,ink)
            } else node.visibility=View.INVISIBLE
        }
        canvas.restore()
        if (showingDetails) {
            pen.color=ink
            canvas.drawRoundRect(14f,height-210,width-14,height-80,18f,18f,pen)
            label("200 entries",36f,height-166,22f,paper,true)
            label(titles.firstOrNull() ?: "",36f,height-124,16f,paper)
        }
        pen.color=teal
        canvas.drawRoundRect(width/2-111,height-68,width/2+111,height-12,28f,28f,pen)
        pen.textAlign=Paint.Align.CENTER
        label(if(showingDetails)"Close details" else "Notebook details",width/2,height-34,17f,Color.WHITE,true)
        pen.textAlign=Paint.Align.LEFT
        if (!drawFrame(device,bitmap)) Log.e("HirselNotes","Presentation failed")
        if (fling) {
            val elapsed = Debug.threadCpuTimeNanos()-start
            peak = max(peak,elapsed)
            cpu += elapsed
            frames++
            if (!scroller.isFinished) schedule()
        }
        if (frames>0 && scroller.isFinished) {
            Log.i("HirselNotes","fling frames=$frames cpu_ns=$cpu peak_ns=$peak")
            frames=0
        }
    }
}
