package ng.name.nsikak.phonecam.stream

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Wire protocol v1. Must match desktop/src/protocol.h. */
object Protocol {
    const val LOCAL_SOCKET_NAME = "phonecam"
    const val HEADER_SIZE = 16

    const val TYPE_INFO = 1
    const val TYPE_CONFIG = 2
    const val TYPE_VIDEO = 3
    const val FLAG_KEY = 1

    const val CMD_REQUEST_KEYFRAME = 1
    const val CMD_SET_BITRATE = 2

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

    fun infoPacket(width: Int, height: Int, fps: Int, rotation: Int, front: Boolean): Packet {
        val b = ByteBuffer.allocate(9).order(ByteOrder.BIG_ENDIAN)
        b.putShort(width.toShort()).putShort(height.toShort())
        b.put(fps.toByte()).put(CODEC_H264.toByte())
        b.putShort(rotation.toShort())
        b.put((if (front) 1 else 0).toByte())
        return Packet(TYPE_INFO, 0, 0, b.array())
    }
}
