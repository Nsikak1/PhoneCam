package ng.name.nsikak.phonecam.stream

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Wire protocol v3 (v1 plus extras). Must match desktop/src/protocol.h, which documents it. */
object Protocol {
    const val LOCAL_SOCKET_NAME = "phonecam"
    const val TCP_PORT = 27183
    const val MDNS_TYPE = "_phonecam._tcp."
    const val HEADER_SIZE = 16

    const val TYPE_INFO = 1
    const val TYPE_CONFIG = 2
    const val TYPE_VIDEO = 3
    const val TYPE_AUTH_CHALLENGE = 4
    const val TYPE_AUTH_RESULT = 5
    const val TYPE_DEVICE = 6
    const val TYPE_AUDIO = 7
    const val FLAG_KEY = 1
    const val AUDIO_RATE = 48000

    const val CMD_REQUEST_KEYFRAME = 1
    const val CMD_SET_BITRATE = 2
    const val CMD_SWITCH_CAMERA = 3
    const val CMD_SET_TORCH = 4
    const val CMD_SET_ZOOM = 5
    const val CMD_TAP_FOCUS = 6
    const val CMD_SET_EV = 7
    const val CMD_SET_LOCKS = 8
    const val CMD_SET_AUDIO = 9
    const val CMD_AUTH = 10
    const val CMD_PAIR = 11
    const val CMD_SET_RESOLUTION = 12
    const val CMD_SET_POWER = 13
    const val CMD_SET_FPS = 14

    const val CAP_TORCH = 1
    const val CAP_ZOOM = 2
    const val CAP_FOCUS = 4
    const val CAP_EXPOSURE = 8
    const val CAP_AUDIO = 16

    const val CODEC_H264 = 1

    class Packet(val type: Int, val flags: Int, val ptsUs: Long, val payload: ByteArray) {
        val isKey: Boolean get() = (flags and FLAG_KEY) != 0

        /** 'P' 'C' | type | flags | pts_us (8) | length (4) | payload, big endian. */
        fun toBytes(): ByteArray {
            val b = ByteBuffer.allocate(HEADER_SIZE + payload.size).order(ByteOrder.BIG_ENDIAN)
            b.put(0x50.toByte()).put(0x43.toByte())
            b.put(type.toByte()).put(flags.toByte())
            b.putLong(ptsUs).putInt(payload.size)
            b.put(payload)
            return b.array()
        }
    }

    /** Sent first on every connection: a stable id and the model name (selects the desktop's per-phone profile). */
    fun devicePacket(id: String, model: String) =
        Packet(TYPE_DEVICE, 0, 0, "$id\n$model".toByteArray(Charsets.UTF_8))

    fun infoPacket(
        width: Int, height: Int, fps: Int, rotation: Int, front: Boolean, api: Int, caps: Int,
    ): Packet {
        val b = ByteBuffer.allocate(11).order(ByteOrder.BIG_ENDIAN)
        b.putShort(width.toShort()).putShort(height.toShort())
        b.put(fps.toByte()).put(CODEC_H264.toByte())
        b.putShort(rotation.toShort())
        b.put((if (front) 1 else 0).toByte())
        b.put(api.toByte()).put(caps.toByte())
        return Packet(TYPE_INFO, 0, 0, b.array())
    }
}
