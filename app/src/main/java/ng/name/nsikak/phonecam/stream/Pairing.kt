package ng.name.nsikak.phonecam.stream

import android.content.Context
import android.content.SharedPreferences
import java.security.MessageDigest
import java.security.SecureRandom
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/**
 * Wi-Fi login. USB needs none (adb is already trusted). See desktop/src/auth.h for the maths and
 * the threat model: it keeps other LAN devices from using the camera; it does not encrypt video.
 */
object Pairing {
    private const val CODE_LIFETIME_MS = 120_000L
    private const val MAX_ATTEMPTS = 5

    private var prefs: SharedPreferences? = null
    private val rnd = SecureRandom()
    private var code: String? = null
    private var codeExpiresAt = 0L
    private var attempts = 0

    lateinit var phoneId: ByteArray
        private set

    @Synchronized
    fun init(context: Context) {
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("phonecam_pairing", Context.MODE_PRIVATE)
        prefs = p
        val saved = p.getString("phone_id", null)
        phoneId = if (saved != null && saved.length == 16) fromHex(saved) else {
            ByteArray(8).also { rnd.nextBytes(it); p.edit().putString("phone_id", toHex(it)).apply() }
        }
    }

    /** Starts a pairing window and returns the 6-digit code to show on screen. */
    @Synchronized
    fun openPairing(): String {
        val c = "%06d".format(rnd.nextInt(1_000_000))
        code = c
        codeExpiresAt = System.currentTimeMillis() + CODE_LIFETIME_MS
        attempts = 0
        return c
    }

    @Synchronized
    fun currentCode(): String? {
        if (code != null && System.currentTimeMillis() > codeExpiresAt) code = null
        return code
    }

    fun secondsLeft(): Int = ((codeExpiresAt - System.currentTimeMillis()) / 1000).toInt().coerceAtLeast(0)

    fun pairedCount(): Int = prefs?.all?.keys?.count { it.startsWith("c_") } ?: 0

    fun unpairAll() {
        val p = prefs ?: return
        val e = p.edit()
        p.all.keys.filter { it.startsWith("c_") }.forEach { e.remove(it) }
        e.apply()
    }

    @Synchronized
    fun tryPair(nonce: ByteArray, clientId: ByteArray, proof: ByteArray): Boolean {
        val c = currentCode() ?: return false
        if (attempts >= MAX_ATTEMPTS) { code = null; return false }
        val key = c.toByteArray()
        val good = hmac(key, "pair".toByteArray() + nonce + clientId)
        if (!MessageDigest.isEqual(good, proof)) {
            if (++attempts >= MAX_ATTEMPTS) code = null
            return false
        }
        val secret = hmac(key, "secret".toByteArray() + nonce + clientId)
        prefs?.edit()?.putString("c_" + toHex(clientId), toHex(secret))?.apply()
        code = null
        return true
    }

    fun verifyAuth(nonce: ByteArray, clientId: ByteArray, proof: ByteArray): Boolean {
        val hex = prefs?.getString("c_" + toHex(clientId), null) ?: return false
        val good = hmac(fromHex(hex), "auth".toByteArray() + nonce + clientId)
        return MessageDigest.isEqual(good, proof)
    }

    private fun hmac(key: ByteArray, msg: ByteArray): ByteArray {
        val m = Mac.getInstance("HmacSHA256")
        m.init(SecretKeySpec(key, "HmacSHA256"))
        return m.doFinal(msg)
    }

    private fun toHex(b: ByteArray) = b.joinToString("") { "%02x".format(it) }
    private fun fromHex(s: String) = ByteArray(s.length / 2) { s.substring(it * 2, it * 2 + 2).toInt(16).toByte() }
}
