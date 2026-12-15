package ng.name.nsikak.phonecam.stream

import android.content.Context
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.media.audiofx.AcousticEchoCanceler
import android.media.audiofx.NoiseSuppressor
import android.os.Process
import android.os.SystemClock
import android.util.Log

/**
 * Phone microphone -> raw PCM packets (16-bit LE, 48 kHz, mono, 20 ms each) for the desktop's
 * "PhoneCam Microphone". Runs only while the desktop asks for it (CMD_SET_AUDIO) and a desktop is connected.
 */
object AudioStreamer {
    private const val TAG = "PhoneCam"
    private const val CHUNK_SAMPLES = Protocol.AUDIO_RATE / 50   // 20 ms

    @Volatile private var running = false
    private var thread: Thread? = null
    @Volatile var note = ""
        private set

    fun permitted(context: Context): Boolean =
        context.checkPermission(android.Manifest.permission.RECORD_AUDIO, Process.myPid(), Process.myUid()) ==
            PackageManager.PERMISSION_GRANTED

    @Synchronized
    fun start(context: Context): Boolean {
        if (running) return true
        if (!permitted(context)) {
            note = "microphone permission not granted"
            Log.w(TAG, "audio: $note")
            return false
        }
        running = true
        thread = Thread({ loop() }, "PhoneCam-audio").also { it.start() }
        return true
    }

    @Synchronized
    fun stop() {
        running = false
        thread = null
    }

    private fun loop() {
        val minBuf = AudioRecord.getMinBufferSize(
            Protocol.AUDIO_RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
        val rec = try {
            AudioRecord(
                MediaRecorder.AudioSource.MIC, Protocol.AUDIO_RATE, AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT, maxOf(minBuf, CHUNK_SAMPLES * 2 * 6))
        } catch (t: Throwable) {
            note = "cannot open the microphone: ${t.message}"
            Log.w(TAG, note, t)
            running = false
            return
        }
        if (rec.state != AudioRecord.STATE_INITIALIZED) {
            note = "microphone did not initialise"
            Log.w(TAG, note)
            rec.release()
            running = false
            return
        }
        // Gentle clean-up for calls when the phone offers it; ignore failures.
        try { if (NoiseSuppressor.isAvailable()) NoiseSuppressor.create(rec.audioSessionId)?.enabled = true } catch (_: Throwable) {}
        try { if (AcousticEchoCanceler.isAvailable()) AcousticEchoCanceler.create(rec.audioSessionId)?.enabled = true } catch (_: Throwable) {}
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO)
            rec.startRecording()
            note = ""
            Log.i(TAG, "audio: recording ${Protocol.AUDIO_RATE} Hz mono")
            val buf = ByteArray(CHUNK_SAMPLES * 2)
            while (running) {
                var got = 0
                while (running && got < buf.size) {
                    val n = rec.read(buf, got, buf.size - got)
                    if (n <= 0) { running = false; break }
                    got += n
                }
                if (got == buf.size) StreamPipeline.offerAudio(buf.copyOf(), SystemClock.elapsedRealtimeNanos() / 1000)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "audio loop failed", t)
        } finally {
            try { rec.stop() } catch (_: Throwable) {}
            rec.release()
            running = false
            Log.i(TAG, "audio: stopped")
        }
    }
}
