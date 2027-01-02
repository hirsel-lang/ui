package ai.hirsel.ui

import android.content.Context
import android.graphics.PixelFormat
import android.os.Handler
import android.os.Looper
import android.view.Choreographer
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.lang.ref.WeakReference
import java.nio.ByteBuffer
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.ReentrantReadWriteLock

/**
 * A single frame submission to the shared Vulkan renderer.
 *
 * All [ByteBuffer]s must be direct (`isDirect == true`) and large enough to hold
 * the specified number of little-endian 32-bit words.
 *
 * When [updateImages] is `true`:
 * - [imagesEdited] == `null` treats the entire `[0, imagesWords)` image buffer as edited.
 * - [imagesEdited] with length 0 (`LongArray(0)`) marks an append-only update (only words
 *   beyond what the renderer already holds are uploaded).
 * - Non-empty [imagesEdited] holds pairs of half-open `[startWord, endWord)` word offsets
 *   within `[0, imagesWords]` to re-upload in place.
 */
data class HirselFrame(
    val instances: ByteBuffer,
    val instancesWords: Long,
    val outlines: ByteBuffer? = null,
    val outlinesWords: Long = 0L,
    val updateOutlines: Boolean = false,
    val images: ByteBuffer? = null,
    val imagesWords: Long = 0L,
    val imagesEdited: LongArray? = null,
    val updateImages: Boolean = false,
    val viewportW: Float,
    val viewportH: Float,
    val scaleFactor: Float,
    val bgRgba: Int,
) {
    internal fun validate() {
        validateDirectBuffer(instances, instancesWords, "instances")
        if (updateOutlines) {
            validateDirectBuffer(outlines, outlinesWords, "outlines")
        }
        if (updateImages) {
            validateDirectBuffer(images, imagesWords, "images")
            val spans = imagesEdited
            if (spans != null) {
                if ((spans.size and 1) != 0) {
                    throw IllegalArgumentException("imagesEdited length (${spans.size}) must be even ([startWord, endWord) pairs)")
                }
                var i = 0
                while (i < spans.size) {
                    val start = spans[i]
                    val end = spans[i + 1]
                    if (start < 0L || end < start || end > imagesWords) {
                        throw IllegalArgumentException(
                            "imagesEdited span [$start, $end) is out of bounds for imagesWords=$imagesWords",
                        )
                    }
                    i += 2
                }
            }
        }
    }

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is HirselFrame) return false
        return instances == other.instances &&
            instancesWords == other.instancesWords &&
            outlines == other.outlines &&
            outlinesWords == other.outlinesWords &&
            updateOutlines == other.updateOutlines &&
            images == other.images &&
            imagesWords == other.imagesWords &&
            imagesEdited.contentEquals(other.imagesEdited) &&
            updateImages == other.updateImages &&
            viewportW == other.viewportW &&
            viewportH == other.viewportH &&
            scaleFactor == other.scaleFactor &&
            bgRgba == other.bgRgba
    }

    override fun hashCode(): Int {
        var r = instances.hashCode()
        r = 31 * r + instancesWords.hashCode()
        r = 31 * r + (outlines?.hashCode() ?: 0)
        r = 31 * r + outlinesWords.hashCode()
        r = 31 * r + updateOutlines.hashCode()
        r = 31 * r + (images?.hashCode() ?: 0)
        r = 31 * r + imagesWords.hashCode()
        r = 31 * r + (imagesEdited?.contentHashCode() ?: 0)
        r = 31 * r + updateImages.hashCode()
        r = 31 * r + viewportW.hashCode()
        r = 31 * r + viewportH.hashCode()
        r = 31 * r + scaleFactor.hashCode()
        r = 31 * r + bgRgba
        return r
    }

    companion object {
        private fun validateDirectBuffer(buf: ByteBuffer?, words: Long, name: String) {
            if (words < 0L) {
                throw IllegalArgumentException("$name word count ($words) must be >= 0")
            }
            if (words == 0L) {
                if (buf != null && !buf.isDirect) {
                    throw IllegalArgumentException("$name must be a direct ByteBuffer")
                }
                return
            }
            if (buf == null) {
                throw IllegalArgumentException("$name buffer is null for word count $words")
            }
            if (!buf.isDirect) {
                throw IllegalArgumentException("$name must be a direct ByteBuffer")
            }
            val maxWords = buf.capacity().toLong() / 4L
            if (words > maxWords) {
                throw IllegalArgumentException(
                    "$name word count ($words) exceeds direct buffer capacity (${buf.capacity()} bytes)",
                )
            }
        }
    }
}

data class HirselRendererStats(
    val framesShown: Long,
    val framesNotShown: Long,
    val submitErrors: Long,
    val createCount: Long,
    val attachRetained: Long,
    val attachReupload: Long,
    val attachErrors: Long,
    val detachCount: Long,
    val sameWindowRecoveries: Long,
    val uploadedBytes: Long,
    val cpuSamples: Long,
    val cpuTotalNs: Long,
    val cpuMaxNs: Long,
    val maxDetachWaitNs: Long,
    val lastError: Long,
    val isAttached: Boolean,
)

interface HirselFrameSink {
    fun submitFrame(frame: HirselFrame)
}

class HirselRenderer {
    companion object {
        init {
            System.loadLibrary("hirsel_android_surface")
        }
    }

    private val handleLock = ReentrantReadWriteLock()
    private var nativeHandle: Long = nativeCreate().also {
        if (it == 0L) {
            throw IllegalStateException("Failed to create HirselRenderer native host")
        }
    }
    private val mainHandler = Handler(Looper.getMainLooper())
    private val nextToken = AtomicLong(0L)

    private val viewLock = Any()
    private var activeViewRef: WeakReference<HirselSurfaceView>? = null
    private var activeToken: Long = 0L

    private inline fun <T> withHandle(default: T, block: (Long) -> T): T {
        val lock = handleLock.readLock()
        lock.lock()
        try {
            val h = nativeHandle
            return if (h != 0L) block(h) else default
        } finally {
            lock.unlock()
        }
    }

    internal fun allocateSurfaceToken(): Long = nextToken.incrementAndGet()

    internal fun setActiveView(view: HirselSurfaceView, token: Long) {
        synchronized(viewLock) {
            activeViewRef = WeakReference(view)
            activeToken = token
        }
    }

    internal fun clearActiveView(view: HirselSurfaceView, token: Long) {
        synchronized(viewLock) {
            val cur = activeViewRef?.get()
            if (cur === view && (token == 0L || activeToken == token)) {
                activeViewRef = null
                activeToken = 0L
            }
        }
    }

    private fun currentActiveView(): HirselSurfaceView? = synchronized(viewLock) {
        activeViewRef?.get()
    }

    fun isOpen(): Boolean = withHandle(false) { true }

    fun onSurfaceCreated(surfaceToken: Long, surface: Surface, width: Int, height: Int) {
        withHandle(Unit) { h -> nativeSurfaceCreated(h, surfaceToken, surface, width, height) }
    }

    fun onSurfaceChanged(surfaceToken: Long, surface: Surface, width: Int, height: Int) {
        withHandle(Unit) { h -> nativeSurfaceChanged(h, surfaceToken, surface, width, height) }
    }

    fun onSurfaceDestroyed(surfaceToken: Long): Long =
        withHandle(0L) { h -> nativeSurfaceDestroyed(h, surfaceToken) }

    fun setPaused(surfaceToken: Long, paused: Boolean): Boolean =
        withHandle(false) { h -> nativeSetPaused(h, surfaceToken, paused) }

    fun postFrame(frame: HirselFrame) {
        frame.validate()
        withHandle(Unit) { h ->
            nativePostFrame(
                h,
                frame.instances,
                frame.instancesWords,
                frame.outlines,
                frame.outlinesWords,
                frame.updateOutlines,
                frame.images,
                frame.imagesWords,
                frame.imagesEdited,
                frame.updateImages,
                frame.viewportW,
                frame.viewportH,
                frame.scaleFactor,
                frame.bgRgba,
            )
        }
    }

    fun onVsync() {
        withHandle(Unit) { h -> nativeOnVsync(h) }
    }

    fun stats(): HirselRendererStats {
        val a = withHandle(LongArray(16)) { h -> nativeGetStats(h) }
        return HirselRendererStats(
            framesShown = a[0],
            framesNotShown = a[1],
            submitErrors = a[2],
            createCount = a[3],
            attachRetained = a[4],
            attachReupload = a[5],
            attachErrors = a[6],
            detachCount = a[7],
            sameWindowRecoveries = a[8],
            uploadedBytes = a[9],
            cpuSamples = a[10],
            cpuTotalNs = a[11],
            cpuMaxNs = a[12],
            maxDetachWaitNs = a[13],
            lastError = a[14],
            isAttached = a[15] != 0L,
        )
    }

    fun resetTiming() {
        withHandle(Unit) { h -> nativeResetTiming(h) }
    }

    fun describe(): String = withHandle("") { h -> nativeDescribe(h) }

    fun destroy() {
        val h: Long
        val lock = handleLock.writeLock()
        lock.lock()
        try {
            h = nativeHandle
            nativeHandle = 0L
        } finally {
            lock.unlock()
        }
        synchronized(viewLock) {
            activeViewRef = null
            activeToken = 0L
        }
        if (h != 0L) nativeDestroy(h)
    }

    @Suppress("unused")
    private fun onRetryNeeded() {
        mainHandler.post {
            currentActiveView()?.requestRetryFrame()
        }
    }

    @Suppress("unused")
    private fun onRendererError(code: Int) {
        mainHandler.post {
            currentActiveView()?.dispatchRendererError(code)
        }
    }

    private external fun nativeCreate(): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeSurfaceCreated(handle: Long, surfaceToken: Long, surface: Surface, width: Int, height: Int)
    private external fun nativeSurfaceChanged(handle: Long, surfaceToken: Long, surface: Surface, width: Int, height: Int)
    private external fun nativeSurfaceDestroyed(handle: Long, surfaceToken: Long): Long
    private external fun nativeSetPaused(handle: Long, surfaceToken: Long, paused: Boolean): Boolean
    private external fun nativePostFrame(
        handle: Long,
        instances: ByteBuffer,
        instancesWords: Long,
        outlines: ByteBuffer?,
        outlinesWords: Long,
        updateOutlines: Boolean,
        images: ByteBuffer?,
        imagesWords: Long,
        imagesEdited: LongArray?,
        updateImages: Boolean,
        viewportW: Float,
        viewportH: Float,
        scaleFactor: Float,
        bgRgba: Int,
    )
    private external fun nativeOnVsync(handle: Long)
    private external fun nativeGetStats(handle: Long): LongArray
    private external fun nativeResetTiming(handle: Long)
    private external fun nativeDescribe(handle: Long): String
}

class HirselSurfaceView(
    context: Context,
    val renderer: HirselRenderer,
) : SurfaceView(context), SurfaceHolder.Callback, Choreographer.FrameCallback, HirselFrameSink {

    private val mainHandler = Handler(Looper.getMainLooper())
    private val pendingMainSchedule = AtomicBoolean(false)

    private var surfaceToken = 0L
    private var hasWindow = false
    private var paused = false
    private var frameDue = false
    private var choreographerScheduled = false

    var onSizeUpdated: ((Int, Int) -> Unit)? = null
    var onError: ((Int) -> Unit)? = null
    var onSurfaceDetachNs: ((Long) -> Unit)? = null

    init {
        holder.setFormat(PixelFormat.OPAQUE)
        holder.addCallback(this)
    }

    override fun submitFrame(frame: HirselFrame) {
        frame.validate()
        renderer.postFrame(frame)
        if (Looper.myLooper() === Looper.getMainLooper()) {
            frameDue = true
            scheduleIfActive()
        } else if (pendingMainSchedule.compareAndSet(false, true)) {
            mainHandler.post {
                pendingMainSchedule.set(false)
                frameDue = true
                scheduleIfActive()
            }
        }
    }

    fun onPause() {
        paused = true
        cancelChoreographer()
        val tok = surfaceToken
        if (tok != 0L) renderer.setPaused(tok, true)
    }

    fun onResume() {
        paused = false
        val tok = surfaceToken
        if (tok != 0L) {
            renderer.setActiveView(this, tok)
            if (renderer.setPaused(tok, false)) {
                frameDue = true
            }
            scheduleIfActive()
        }
    }

    internal fun requestRetryFrame() {
        frameDue = true
        scheduleIfActive()
    }

    internal fun dispatchRendererError(code: Int) {
        onError?.invoke(code)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        val tok = renderer.allocateSurfaceToken()
        surfaceToken = tok
        hasWindow = true
        renderer.setActiveView(this, tok)
        renderer.onSurfaceCreated(tok, holder.surface, width, height)
        if (paused) {
            renderer.setPaused(tok, true)
        }
        frameDue = true
        scheduleIfActive()
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (width <= 0 || height <= 0) return
        val tok = surfaceToken
        if (tok == 0L) return
        renderer.onSurfaceChanged(tok, holder.surface, width, height)
        onSizeUpdated?.invoke(width, height)
        frameDue = true
        scheduleIfActive()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        hasWindow = false
        cancelChoreographer()
        val tok = surfaceToken
        surfaceToken = 0L
        renderer.clearActiveView(this, tok)
        val elapsedNs = if (tok != 0L) renderer.onSurfaceDestroyed(tok) else 0L
        onSurfaceDetachNs?.invoke(elapsedNs)
    }

    override fun onDetachedFromWindow() {
        cancelChoreographer()
        renderer.clearActiveView(this, surfaceToken)
        super.onDetachedFromWindow()
    }

    override fun doFrame(frameTimeNanos: Long) {
        choreographerScheduled = false
        if (!hasWindow || paused || !frameDue) return
        frameDue = false
        renderer.onVsync()
    }

    private fun scheduleIfActive() {
        if (!hasWindow || paused || !frameDue || choreographerScheduled) return
        choreographerScheduled = true
        Choreographer.getInstance().postFrameCallback(this)
    }

    private fun cancelChoreographer() {
        if (!choreographerScheduled) return
        choreographerScheduled = false
        Choreographer.getInstance().removeFrameCallback(this)
    }
}
