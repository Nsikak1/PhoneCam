package ng.name.nsikak.phonecam.stream

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.os.Build
import android.util.Log
import java.net.Inet4Address
import java.net.NetworkInterface

/** Advertises the Wi-Fi stream as _phonecam._tcp so the desktop can find the phone without an IP. */
object Nsd {
    private const val TAG = "PhoneCam"
    private var manager: NsdManager? = null
    private var listener: NsdManager.RegistrationListener? = null

    @Synchronized
    fun register(context: Context, port: Int) {
        if (listener != null) return
        val nm = context.applicationContext.getSystemService(Context.NSD_SERVICE) as? NsdManager ?: return
        val info = NsdServiceInfo().apply {
            serviceName = "PhoneCam-" + Build.MODEL.replace(Regex("[^A-Za-z0-9]"), "")
            serviceType = Protocol.MDNS_TYPE
            setPort(port)
        }
        val l = object : NsdManager.RegistrationListener {
            override fun onServiceRegistered(i: NsdServiceInfo) { Log.i(TAG, "mDNS registered as ${i.serviceName}") }
            override fun onRegistrationFailed(i: NsdServiceInfo, code: Int) { Log.w(TAG, "mDNS registration failed: $code") }
            override fun onServiceUnregistered(i: NsdServiceInfo) {}
            override fun onUnregistrationFailed(i: NsdServiceInfo, code: Int) {}
        }
        try {
            nm.registerService(info, NsdManager.PROTOCOL_DNS_SD, l)
            manager = nm
            listener = l
        } catch (e: Exception) {
            Log.w(TAG, "mDNS register error", e)
        }
    }

    @Synchronized
    fun unregister() {
        val l = listener ?: return
        try { manager?.unregisterService(l) } catch (_: Exception) {}
        listener = null
        manager = null
    }

    /** First private IPv4 address of this phone (the Wi-Fi address), or null. */
    fun localIp(): String? = try {
        NetworkInterface.getNetworkInterfaces().toList()
            .filter { it.isUp && !it.isLoopback }
            .flatMap { it.inetAddresses.toList() }
            .filterIsInstance<Inet4Address>()
            .firstOrNull { it.isSiteLocalAddress }?.hostAddress
    } catch (_: Exception) { null }
}
