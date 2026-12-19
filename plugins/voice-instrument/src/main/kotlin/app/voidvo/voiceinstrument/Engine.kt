package app.voidvo.voiceinstrument

import android.media.AudioAttributes
import android.media.AudioDeviceInfo
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import java.util.concurrent.atomic.AtomicBoolean

/** Immutable snapshot of the instrument settings shown in the UI and pushed to native. */
data class InstSettings(
    val instrument: Int = 0, // 0 piano, 1 guitar, 2 drums
    val distance: Float = 0.25f,
    val room: Float = 0.35f,
    val mic: Float = 0.6f,
    val volume: Float = 0.9f,
    val monitor: Boolean = false,
)

/**
 * The render loop: renders the synth + space/mic model at 48 kHz, resamples to the mic's
 * recorder rate when needed, and pushes mono samples into the native mix ring so they are
 * mixed into Discord's mic stream.
 */
object Engine {
    private val running = AtomicBoolean(false)
    private var thread: Thread? = null
    @Volatile var settings = InstSettings()
        private set
    /** Mirrored from Monitor so the loop keeps rendering while "hear yourself" is on. */
    @Volatile var monitorOn = false

    fun start() {
        if (!Native.loaded) return
        if (running.get() && thread?.isAlive == true) return
        Native.initEngine()
        apply(settings)
        running.set(true)
        if (thread == null || thread?.isAlive != true) {
            thread = Thread({ loop() }, "VoiceInstrument-Render").apply { isDaemon = true; start() }
        }
    }

    fun stop() {
        running.set(false)
        thread = null
        if (Native.loaded) runCatching { Native.allOff() }
        runCatching { Native.mixClear() }
    }

    fun apply(s: InstSettings) {
        settings = s
        if (!Native.loaded) return
        runCatching {
            Native.setParams(s.distance, s.room, s.mic, s.volume)
            Native.mixVolume(1.0f)
        }
    }

    fun noteOn(instrument: Int, midi: Float, velocity: Float) {
        if (Native.loaded) runCatching { Native.noteOn(instrument, midi, velocity) }
    }

    fun noteOff(instrument: Int, midi: Float) {
        if (Native.loaded) runCatching { Native.noteOff(instrument, midi) }
    }

    fun allOff() {
        if (Native.loaded) runCatching { Native.allOff() }
    }

    private fun loop() {
        val frames = 480 // 10 ms @ 48 kHz
        val stereo = FloatArray(frames * 2)
        val monoOut = FloatArray((frames * 48000 / 8000) + 8)
        var resamplePos = 0.0 // carry-over position for the 48k → recorder-rate resampler
        while (running.get()) {
            val recorders = runCatching { Native.recorders() }.getOrDefault(0)
            val active = runCatching { Native.activeVoices() }.getOrDefault(0)
            // Outside a call and with monitoring off, nothing can hear us: drop the notes
            // so old audio never bleeds into a call joined later.
            if (recorders <= 0 && !monitorOn) {
                if (active > 0) runCatching { Native.allOff() }
                if (runCatching { Native.mixPending() }.getOrDefault(0) > 0) runCatching { Native.mixClear() }
                Thread.sleep(20)
                continue
            }
            val pending = runCatching { Native.mixPending() }.getOrDefault(0)
            val outRate = runCatching { Native.mixRate() }.getOrDefault(48000).coerceIn(8000, 48000)
            // Keep the ring around 100 ms; don't run ahead when the recorder isn't draining it.
            if (pending > outRate / 5) {
                Thread.sleep(12)
                continue
            }
            val got = runCatching { Native.render(stereo, frames) }.getOrDefault(0)
            if (got <= 0) {
                Thread.sleep(12)
                continue
            }
            // Downmix to mono and resample 48k → outRate with linear interpolation.
            val ratio = 48000.0 / outRate
            var outIdx = 0
            var pos = resamplePos
            while (pos < got - 1) {
                val i0 = pos.toInt()
                val frac = (pos - i0).toFloat()
                val a = (stereo[i0 * 2] + stereo[i0 * 2 + 1]) * 0.5f
                val b = (stereo[(i0 + 1) * 2] + stereo[(i0 + 1) * 2 + 1]) * 0.5f
                monoOut[outIdx++] = a + (b - a) * frac
                pos += ratio
            }
            resamplePos = pos - got
            if (resamplePos < 0) resamplePos = 0.0
            if (recorders > 0 && outIdx > 0) {
                runCatching { Native.mixPush(monoOut, outIdx) }
            }
        }
    }
}

/** "Hear yourself": plays the rendered instrument into your headphones. */
object Monitor {
    @Volatile var on = false
        private set
    private val running = AtomicBoolean(false)
    private var thread: Thread? = null

    fun headphonesConnected(ctx: android.content.Context): Boolean {
        val am = ctx.getSystemService(android.content.Context.AUDIO_SERVICE) as AudioManager
        return am.getDevices(AudioManager.GET_DEVICES_OUTPUTS).any {
            it.type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES || it.type == AudioDeviceInfo.TYPE_WIRED_HEADSET ||
                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO || it.type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP ||
                it.type == AudioDeviceInfo.TYPE_USB_HEADSET || it.type == AudioDeviceInfo.TYPE_BLE_HEADSET
        }
    }

    /** Returns false if it can't turn on (no headphones). */
    fun setOn(ctx: android.content.Context, value: Boolean): Boolean {
        if (value == on) return true
        if (value && !headphonesConnected(ctx)) return false
        on = value
        Engine.monitorOn = value
        running.set(value)
        if (Native.loaded) runCatching { Native.setMonitor(value) }
        if (value) {
            thread = Thread({ play() }, "VoiceInstrument-Monitor").apply { isDaemon = true; start() }
        } else {
            thread = null
        }
        return true
    }

    private fun play() {
        val rate = 48000
        val minBuf = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_FLOAT)
        val track = AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build(),
            )
            .setAudioFormat(
                AudioFormat.Builder().setSampleRate(rate).setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                    .setEncoding(AudioFormat.ENCODING_PCM_FLOAT).build(),
            )
            .setBufferSizeInBytes(maxOf(minBuf, rate / 10 * 4))
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
            .build()
        val buf = FloatArray(rate / 10)
        try {
            track.play()
            while (running.get()) {
                val got = runCatching { Native.readMonitor(buf, rate / 12) }.getOrDefault(0)
                if (got > 0) track.write(buf, 0, got, AudioTrack.WRITE_BLOCKING) else Thread.sleep(10)
            }
        } catch (_: Throwable) {
        } finally {
            runCatching { Native.setMonitor(false) }
            runCatching { track.stop() }
            runCatching { track.release() }
        }
    }
}
