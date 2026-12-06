package dev.sshoverweb.phone

import java.security.MessageDigest
import java.security.cert.CertificateException
import java.security.cert.X509Certificate
import java.util.concurrent.TimeUnit
import javax.net.ssl.SSLContext
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString
import okio.ByteString.Companion.toByteString

/** One WebSocket to the sshOverWeb server. Frames: [0x00|bytes] input, [0x01|cols16|rows16] resize. */
class Link(private val l: Listener, private val pin: String? = null) {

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
        ws = (if (pin != null) pinned(pin) else client).newWebSocket(req, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) = l.onOpen()
            override fun onMessage(webSocket: WebSocket, text: String) = l.onText(text)
            override fun onMessage(webSocket: WebSocket, bytes: ByteString) = l.onBinary(bytes.toByteArray())
            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) = finish("closed")
            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) =
                finish(t.message ?: "connection failed")
        })
    }

    /** Trust exactly one certificate: the self-signed LAN one whose SHA-256 came in the pairing QR code. */
    private fun pinned(fp: String): OkHttpClient {
        val trust = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<X509Certificate>, authType: String) {
                throw CertificateException("no client certificates")
            }

            override fun checkServerTrusted(chain: Array<X509Certificate>, authType: String) {
                val d = MessageDigest.getInstance("SHA-256").digest(chain[0].encoded)
                val hex = d.joinToString("") { "%02x".format(it) }
                if (!hex.equals(fp, ignoreCase = true)) {
                    throw CertificateException("the server certificate is not the one you linked")
                }
            }

            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
        }
        val ctx = SSLContext.getInstance("TLS")
        ctx.init(null, arrayOf<TrustManager>(trust), null)
        return client.newBuilder()
            .sslSocketFactory(ctx.socketFactory, trust)
            .hostnameVerifier { _, _ -> true } // identity is the pinned certificate, not a host name
            .build()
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
