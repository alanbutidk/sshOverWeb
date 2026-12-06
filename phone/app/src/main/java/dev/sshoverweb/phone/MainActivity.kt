package dev.sshoverweb.phone

import android.annotation.SuppressLint
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.util.Base64
import android.view.Gravity
import android.view.View
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import androidx.webkit.WebViewAssetLoader
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import org.json.JSONObject

class MainActivity : AppCompatActivity() {

    private val BG = Color.parseColor("#0f1117")
    private val PANEL = Color.parseColor("#1a1d2b")
    private val KEY = Color.parseColor("#262b40")
    private val FG = Color.parseColor("#c0caf5")
    private val GRAY = Color.parseColor("#6f7894")
    private val ACC = Color.parseColor("#7dcfff")

    private val ui = Handler(Looper.getMainLooper())
    private val prefs by lazy { getSharedPreferences("sow", Context.MODE_PRIVATE) }

    private lateinit var form: ScrollView
    private lateinit var termPanel: LinearLayout
    private lateinit var web: WebView
    private lateinit var addr: EditText
    private lateinit var key: EditText
    private lateinit var prog: EditText
    private lateinit var msg: TextView
    private lateinit var termStatus: TextView
    private lateinit var symInner: LinearLayout
    private val modBtn = HashMap<String, Button>()

    private var ctrl = false
    private var alt = false
    private var shift = false
    private var fn = false

    private var link: Link? = null
    private var cols = 80
    private var rows = 24
    private var pendingStart: (() -> Unit)? = null

    private val keepAlive = object : Runnable {
        override fun run() {
            link?.resize(cols, rows) // same-size resize keeps idle connections open
            ui.postDelayed(this, 25000)
        }
    }

    private val scan = registerForActivityResult(ScanContract()) { r -> r.contents?.let { handleLink(it) } }

    // ------------------------------------------------------------ lifecycle

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = FrameLayout(this).apply { setBackgroundColor(BG) }
        form = buildForm()
        termPanel = buildTerminal()
        termPanel.visibility = View.GONE
        root.addView(form)
        root.addView(termPanel)
        setContentView(root)

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (termPanel.visibility == View.VISIBLE) showForm()
                else {
                    isEnabled = false
                    onBackPressedDispatcher.onBackPressed()
                }
            }
        })
        intent?.data?.let { if (it.scheme == "sshow") handleLink(it.toString()) }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        intent.data?.let { if (it.scheme == "sshow") handleLink(it.toString()) }
    }

    override fun onDestroy() {
        link?.close()
        ui.removeCallbacksAndMessages(null)
        super.onDestroy()
    }

    // ------------------------------------------------------------ screens

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private fun label(t: String, sp: Float, bold: Boolean, color: Int = FG) = TextView(this).apply {
        text = t
        textSize = sp
        setTextColor(color)
        typeface = Typeface.create(Typeface.MONOSPACE, if (bold) Typeface.BOLD else Typeface.NORMAL)
        setPadding(0, dp(4), 0, dp(8))
    }

    private fun field(hint: String, secret: Boolean) = EditText(this).apply {
        this.hint = hint
        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
        setHintTextColor(GRAY)
        setTextColor(FG)
        typeface = Typeface.MONOSPACE
        textSize = 14f
        setSingleLine()
        inputType = InputType.TYPE_CLASS_TEXT or
            (if (secret) InputType.TYPE_TEXT_VARIATION_PASSWORD else InputType.TYPE_TEXT_VARIATION_URI)
        setBackgroundColor(PANEL)
        setPadding(dp(12), dp(12), dp(12), dp(12))
        layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(10) }
    }

    private fun button(t: String, f: () -> Unit) = Button(this).apply {
        text = t
        isAllCaps = false
        setOnClickListener { f() }
        layoutParams = LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(8) }
    }

    private fun buildForm(): ScrollView {
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(48), dp(20), dp(24))
        }
        col.addView(label("sshOverWeb Phone", 22f, true))
        col.addView(label("Link this phone once, then connect without a key.", 13f, false, GRAY))
        addr = field("Server address (192.168.1.2:8080 or https://...)", false)
        addr.setText(prefs.getString("addr", ""))
        key = field("Session key (leave empty once linked)", true)
        prog = field("Program (cmd.exe, pwsh.exe, ssh.exe user@host)", false)
        prog.setText(prefs.getString("prog", "cmd.exe"))
        msg = label("", 13f, false, ACC)
        col.addView(addr)
        col.addView(key)
        col.addView(prog)
        col.addView(button("Connect") { connect() })
        col.addView(button("Link this phone (scan QR)") {
            scan.launch(
                ScanOptions().setPrompt("Scan the link-your-phone code")
                    .setBeepEnabled(false).setOrientationLocked(false)
            )
        })
        col.addView(msg)
        refreshLinked()
        return ScrollView(this).apply { addView(col) }
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun buildTerminal(): LinearLayout {
        val p = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        val top = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(PANEL)
            setPadding(dp(10), dp(8), dp(6), dp(2))
        }
        termStatus = label("", 12f, false, GRAY)
        termStatus.layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
        top.addView(termStatus)
        top.addView(keyBtn("Disconnect") { showForm() })

        val loader = WebViewAssetLoader.Builder()
            .addPathHandler("/assets/", WebViewAssetLoader.AssetsPathHandler(this)).build()
        web = WebView(this).apply {
            setBackgroundColor(BG)
            settings.javaScriptEnabled = true
            addJavascriptInterface(Bridge(), "Android")
            webViewClient = object : WebViewClient() {
                override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest) =
                    loader.shouldInterceptRequest(request.url)
            }
            loadUrl("https://appassets.androidplatform.net/assets/terminal.html")
            layoutParams = LinearLayout.LayoutParams(-1, 0, 1f)
        }

        symInner = LinearLayout(this)
        fillSym()

        p.addView(top)
        p.addView(web)
        p.addView(bar(
            keyBtn("Esc") { send("\u001b") },
            keyBtn("Tab") { send(if (shift) "\u001b[Z" else if (alt) "\u001b\t" else "\t") },
            modKey("Ctrl") { ctrl = !ctrl },
            modKey("Alt") { alt = !alt },
            modKey("Shift") { shift = !shift },
            modKey("Fn") { fn = !fn; fillSym() },
            keyBtn("\u2191") { send(csi('A')) },
            keyBtn("\u2193") { send(csi('B')) },
            keyBtn("\u2190") { send(csi('D')) },
            keyBtn("\u2192") { send(csi('C')) },
            keyBtn("^C") { send("\u0003") },
            keyBtn("Paste") { paste() }
        ))
        p.addView(HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(PANEL)
            addView(symInner)
        })
        return p
    }

    private fun bar(vararg b: Button) = HorizontalScrollView(this).apply {
        isHorizontalScrollBarEnabled = false
        setBackgroundColor(PANEL)
        addView(LinearLayout(context).apply { b.forEach { addView(it) } })
    }

    private fun keyBtn(t: String, f: () -> Unit) = Button(this).apply {
        text = t
        isAllCaps = false
        textSize = 13f
        minWidth = dp(44)
        minimumWidth = dp(44)
        setPadding(dp(10), 0, dp(10), 0)
        setBackgroundColor(KEY)
        setTextColor(FG)
        isFocusable = false // keep the soft keyboard attached to the terminal
        isFocusableInTouchMode = false
        layoutParams = LinearLayout.LayoutParams(-2, dp(40)).apply { setMargins(dp(2), dp(3), dp(2), dp(3)) }
        setOnClickListener { f() }
    }

    private fun modKey(name: String, toggle: () -> Unit): Button =
        keyBtn(name) { toggle(); refreshMods() }.also { modBtn[name] = it }

    private fun refreshMods() {
        fun paint(n: String, on: Boolean) {
            modBtn[n]?.apply {
                setBackgroundColor(if (on) ACC else KEY)
                setTextColor(if (on) BG else FG)
            }
        }
        paint("Ctrl", ctrl); paint("Alt", alt); paint("Shift", shift); paint("Fn", fn)
    }

    private fun fillSym() {
        symInner.removeAllViews()
        if (fn) {
            for (n in 1..12) symInner.addView(keyBtn("F$n") { send(fkey(n)) })
        } else {
            symInner.addView(keyBtn("Home") { send(csi('H')) })
            symInner.addView(keyBtn("End") { send(csi('F')) })
            symInner.addView(keyBtn("PgUp") { send(csi('~', 5)) })
            symInner.addView(keyBtn("PgDn") { send(csi('~', 6)) })
            symInner.addView(keyBtn("Ins") { send(csi('~', 2)) })
            symInner.addView(keyBtn("Del") { send(csi('~', 3)) })
            for (s in listOf("|", "~", "/", "\\", "-", "_", "`", ":", "\$", "&", "*")) {
                symInner.addView(keyBtn(s) { send(applyMods(s)) })
            }
        }
    }

    private fun showTerminal() {
        form.visibility = View.GONE
        termPanel.visibility = View.VISIBLE
        termStatus.text = "connecting..."
        termJs("termStart()") // the page builds the terminal once it is visible and has a size
    }

    private fun showForm() {
        link?.close()
        link = null
        ui.removeCallbacks(keepAlive)
        termPanel.visibility = View.GONE
        form.visibility = View.VISIBLE
    }

    // ------------------------------------------------------------ keys

    private fun mod() = 1 + (if (shift) 1 else 0) + (if (alt) 2 else 0) + (if (ctrl) 4 else 0)

    private fun clearMods() {
        ctrl = false; alt = false; shift = false
        refreshMods()
    }

    private fun send(s: String) {
        link?.input(s.toByteArray())
        clearMods()
    }

    private fun csi(fin: Char, num: Int = 0): String {
        val m = mod()
        return if (fin == '~') (if (m == 1) "\u001b[$num~" else "\u001b[$num;$m~")
        else (if (m == 1) "\u001b[$fin" else "\u001b[1;$m$fin")
    }

    private fun fkey(n: Int): String {
        val m = mod()
        if (n <= 4) {
            val c = "PQRS"[n - 1]
            return if (m == 1) "\u001bO$c" else "\u001b[1;$m$c"
        }
        return csi('~', intArrayOf(15, 17, 18, 19, 20, 21, 23, 24)[n - 5])
    }

    /** Applies the sticky Ctrl/Alt/Shift to one typed character. */
    private fun applyMods(d: String): String {
        if (d.length != 1 || !(ctrl || alt || shift)) return d
        var c = d[0]
        if (shift) c = c.uppercaseChar()
        var out = c.toString()
        if (ctrl) {
            out = when {
                c in 'a'..'z' -> (c.code - 96).toChar().toString()
                c in 'A'..'Z' -> (c.code - 64).toChar().toString()
                c == ' ' || c == '@' -> "\u0000"
                c in '['..'_' -> (c.code - 64).toChar().toString()
                else -> out
            }
        }
        if (alt) out = "\u001b$out"
        return out
    }

    private fun paste() {
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val t = cm.primaryClip?.getItemAt(0)?.coerceToText(this)?.toString()
        if (!t.isNullOrEmpty()) send(t.replace("\n", "\r"))
    }

    // ------------------------------------------------------------ terminal bridge

    inner class Bridge {
        @JavascriptInterface
        fun onInput(d: String) { ui.post { send(applyMods(d)) } }

        @JavascriptInterface
        fun onResize(c: Int, r: Int) {
            ui.post {
                cols = c
                rows = r
                link?.resize(c, r)
                pendingStart?.let { pendingStart = null; it() }
            }
        }
    }

    private fun termJs(js: String) { ui.post { web.evaluateJavascript(js, null) } }

    private fun toTerm(b: ByteArray) = termJs("termWrite('" + Base64.encodeToString(b, Base64.NO_WRAP) + "')")

    // ------------------------------------------------------------ connecting

    private fun say(s: String) { msg.text = s }

    private fun refreshLinked() {
        val dev = prefs.getString("dev", null)
        say(if (dev != null) "This phone is linked (device $dev). Leave the session key empty and press Connect." else "This phone is not linked yet.")
    }

    private fun fpKey(address: String) = "fp:" + address.trim().trimEnd('/')

    private fun pinFor(address: String): String? = prefs.getString(fpKey(address), null)

    private fun wsUrl(raw: String): String? {
        var s = raw.trim().trimEnd('/')
        if (s.isEmpty()) return null
        s = when {
            s.startsWith("https://") -> "wss://" + s.removePrefix("https://")
            s.startsWith("http://") -> "ws://" + s.removePrefix("http://")
            s.startsWith("ws://") || s.startsWith("wss://") -> s
            else -> "ws://$s"
        }
        return if (s.substringAfter("://").contains("/")) s else "$s/ws"
    }

    private fun hex(s: String) = ByteArray(s.length / 2) { s.substring(it * 2, it * 2 + 2).toInt(16).toByte() }

    private fun params(): JSONObject = JSONObject()
        .put("mode", "local")
        .put("cmd", prog.text.toString().trim().ifEmpty { "cmd.exe" })
        .put("cols", cols.toString())
        .put("rows", rows.toString())

    private fun startWhenSized(go: () -> Unit) {
        pendingStart = go
        ui.postDelayed({ pendingStart?.let { pendingStart = null; it() } }, 1500)
    }

    private fun live() {
        termStatus.text = "login sent, waiting for the server..."
        ui.removeCallbacks(keepAlive)
        ui.postDelayed(keepAlive, 25000)
    }

    private fun connect() {
        val url = wsUrl(addr.text.toString()) ?: return say("Enter the server address.")
        val k = key.text.toString().trim()
        val dev = prefs.getString("dev", null)
        if (k.isEmpty() && dev == null) return say("Enter the session key, or link this phone first.")
        key.setText("") // the key changes on every server start; never keep an old one around
        prefs.edit()
            .putString("addr", addr.text.toString().trim())
            .putString("prog", prog.text.toString().trim())
            .apply()
        showTerminal()
        startWhenSized {
            val l = Link(object : Link.Listener {
                override fun onOpen() {
                    if (k.isNotEmpty()) {
                        link?.text(params().put("tok", k).toString())
                        ui.post { live() }
                    } else {
                        link?.text(JSONObject().put("dev", dev).toString())
                    }
                }

                override fun onText(t: String) {
                    val n = runCatching { JSONObject(t).optString("nonce") }.getOrDefault("")
                    if (n.isNotEmpty()) {
                        link?.text(params().put("sig", DeviceKey.sign(hex(n))).toString())
                        ui.post { live() }
                    }
                }

                override fun onBinary(b: ByteArray) {
                    toTerm(b)
                    ui.post { termStatus.text = "connected" }
                }

                override fun onClosed(why: String) {
                    ui.post {
                        toTerm("\r\n[closed: $why]\r\n".toByteArray())
                        termStatus.text = "disconnected"
                    }
                }
            }, pinFor(addr.text.toString()))
            toTerm("[connecting to $url, login: ${if (k.isNotEmpty()) "session key" else "linked phone"}]\r\n".toByteArray())
            link?.close()
            link = l
            l.open(url)
        }
    }

    // ------------------------------------------------------------ link-your-phone

    private fun handleLink(raw: String) {
        val u = Uri.parse(raw)
        val host = u.getQueryParameter("host")
        val code = u.getQueryParameter("code")
        if (u.scheme != "sshow" || host.isNullOrEmpty() || code.isNullOrEmpty()) {
            say("That is not a link-your-phone code.")
            return
        }
        val address = (if (u.getQueryParameter("tls") == "1") "https://" else "") + host
        val fp = u.getQueryParameter("fp")
        addr.setText(address)
        prefs.edit().putString("addr", address)
            .apply { if (!fp.isNullOrEmpty()) putString(fpKey(address), fp) else remove(fpKey(address)) }
            .apply()
        pair(wsUrl(address) ?: return, code, fp)
    }

    private fun pair(url: String, code: String, pin: String?) {
        say("Linking...")
        val l = Link(object : Link.Listener {
            override fun onOpen() {
                link?.text(
                    JSONObject().put("pair", code).put("name", Build.MODEL)
                        .put("pub", DeviceKey.publicKeyB64()).toString()
                )
            }

            override fun onText(t: String) {
                val d = runCatching { JSONObject(t).optString("dev") }.getOrDefault("")
                ui.post {
                    if (d.isNotEmpty()) {
                        prefs.edit().putString("dev", d).apply()
                        key.setText("")
                        refreshLinked()
                    } else {
                        say("The server did not link this phone: $t")
                    }
                }
                link?.close()
            }

            override fun onBinary(b: ByteArray) { ui.post { say(String(b)) } }

            override fun onClosed(why: String) {
                ui.post { if (prefs.getString("dev", null) == null) say("Linking failed: $why") }
            }
        }, pin)
        link?.close()
        link = l
        l.open(url)
    }
}
