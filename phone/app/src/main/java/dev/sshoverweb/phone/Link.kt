package dev.sshoverweb.phone

import java.util.concurrent.TimeUnit
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString
import okio.ByteString.Companion.toByteString

/** One WebSocket to the sshOverWeb server. Frames: [0x00|bytes] input, [0x01|cols16|rows16] resize. */
class Link(private val l: Listener) {

    interface Listener {
        fun onOpen()
        fun onText(t: String)
        fun onBinary(b: ByteArray)
        fun onClosed(why: String)
    }

    private var ws: WebSocket? = null
    @Volatile private var closed = false

    fun open(url: String) {
        val req = Request.Builder().url(url).header("Origin", ORIGIN).build()
        ws = client.newWebSocket(req, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) = l.onOpen()
            override fun onMessage(webSocket: WebSocket, text: String) = l.onText(text)
            override fun onMessage(webSocket: WebSocket, bytes: ByteString) = l.onBinary(bytes.toByteArray())
            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) = finish("closed")
            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) =
                finish(t.message ?: "connection failed")
        })
    }

    private fun finish(why: String) {
        if (!closed) {
            closed = true
            l.onClosed(why)
        }
    }

    fun text(s: String) { ws?.send(s) }

    fun input(b: ByteArray) { ws?.send((byteArrayOf(0) + b).toByteString()) }

    fun resize(c: Int, r: Int) {
        val m = byteArrayOf(1, (c shr 8).toByte(), c.toByte(), (r shr 8).toByte(), r.toByte())
        ws?.send(m.toByteString())
    }

    fun close() {
        closed = true
        ws?.close(1000, null)
    }

    companion object {
        /** The server must be started with --phone (or --pair): it allows this origin. */
        const val ORIGIN = "app://sshoverweb-phone"
        private val client = OkHttpClient.Builder().readTimeout(0, TimeUnit.MILLISECONDS).build()
    }
}
