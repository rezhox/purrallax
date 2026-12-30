package dev.purrallax.app

import android.app.Activity
import android.app.WallpaperManager
import android.content.ComponentName
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import java.io.File
import java.util.concurrent.Executors

/** Native Android UI (Library / Community / Settings). */
class MainActivity : Activity() {
    private val io = Executors.newSingleThreadExecutor()
    private val prefs by lazy { getSharedPreferences("purrallax", MODE_PRIVATE) }
    private val community by lazy {
        CommunityClient {
            "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"
        }
    }

    private lateinit var content: LinearLayout
    private lateinit var navButtons: Map<String, Button>
    private var currentTab = "library"

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.statusBarColor = BG
        window.navigationBarColor = SURFACE

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(BG)
        }

        // Clean single-title header — NO redundant Settings gear icon
        val header = TextView(this).apply {
            text = "Purrallax"
            textSize = 20f
            setTextColor(FG)
            setPadding(dp(20), dp(18), dp(20), dp(12))
        }
        root.addView(header)

        val scroll = ScrollView(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f
            )
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), dp(20))
        }
        scroll.addView(content)
        root.addView(scroll)

        // Bottom 3-tab nav: Library / Community / Settings
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(SURFACE)
            setPadding(dp(8), dp(8), dp(8), dp(10))
        }
        val btns = mutableMapOf<String, Button>()
        for ((key, label) in listOf("library" to "Library", "community" to "Community", "settings" to "Settings")) {
            val b = Button(this).apply {
                text = label
                isAllCaps = false
                textSize = 13f
                setBackgroundColor(Color.TRANSPARENT)
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener { switchTab(key) }
            }
            bar.addView(b)
            btns[key] = b
        }
        navButtons = btns
        root.addView(bar)

        setContentView(root)
        switchTab("library")
    }

    private fun switchTab(tab: String) {
        currentTab = tab
        for ((k, b) in navButtons) {
            b.setTextColor(if (k == tab) FG else MUTED)
        }
        content.removeAllViews()
        when (tab) {
            "library" -> renderLibrary()
            "community" -> renderCommunity()
            "settings" -> renderSettings()
        }
    }

    private fun renderLibrary() {
        val dir = File(filesDir, "community")
        val files = dir.listFiles()?.filter { it.isFile }?.sortedBy { it.name }.orEmpty()

        val addBtn = primaryButton("Choose video from device") {
            val i = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "video/*"
            }
            startActivityForResult(i, REQ_PICK_VIDEO)
        }
        content.addView(addBtn)

        val setBtn = ghostButton("Set live wallpaper") {
            val i = Intent(WallpaperManager.ACTION_CHANGE_LIVE_WALLPAPER).apply {
                putExtra(
                    WallpaperManager.EXTRA_LIVE_WALLPAPER_COMPONENT,
                    ComponentName(this@MainActivity, PurrallaxWallpaperService::class.java),
                )
            }
            startActivity(i)
        }
        content.addView(setBtn)

        val label = TextView(this).apply {
            text = if (files.isEmpty()) "No downloaded wallpapers yet." else "Downloaded (${files.size})"
            setTextColor(MUTED)
            textSize = 13f
            setPadding(0, dp(20), 0, dp(10))
        }
        content.addView(label)

        for (f in files) {
            val row = cardRow(f.name, "Use") {
                prefs.edit().putString("video_uri", Uri.fromFile(f).toString()).apply()
            }
            content.addView(row)
        }
    }

    private fun renderCommunity() {
        val status = TextView(this).apply {
            text = "Loading community wallpapers…"
            setTextColor(MUTED)
            textSize = 13f
            setPadding(0, dp(8), 0, dp(14))
        }
        content.addView(status)

        val listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        content.addView(listBox)

        val dm = resources.displayMetrics
        val upvoted = prefs.getStringSet("upvoted_ids", emptySet())?.toMutableSet() ?: mutableSetOf()

        io.execute {
            try {
                val all = community.list()
                val items = all
                    .filter { it.isCompatibleWith(dm.widthPixels, dm.heightPixels) }
                    .sortedByDescending { it.upvotes + if (upvoted.contains(it.id)) 1 else 0 }
                runOnUiThread {
                    if (currentTab != "community") return@runOnUiThread
                    status.text = when {
                        all.isEmpty() -> "No community wallpapers uploaded yet."
                        items.isEmpty() -> "No wallpapers compatible with this screen orientation yet."
                        else -> ""
                    }
                    for (item in items) {
                        val res = item.resLabel()
                        val meta = "@${item.author} · ${item.kind}" + if (res.isNotEmpty()) " · $res" else ""
                        val votes = item.upvotes + if (upvoted.contains(item.id)) 1 else 0
                        val row = LinearLayout(this).apply {
                            orientation = LinearLayout.HORIZONTAL
                            gravity = Gravity.CENTER_VERTICAL
                            background = rounded(SURFACE, 8, BORDER)
                            setPadding(dp(14), dp(12), dp(14), dp(12))
                            layoutParams = LinearLayout.LayoutParams(
                                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
                            ).apply { bottomMargin = dp(10) }

                            addView(TextView(this@MainActivity).apply {
                                text = "${item.title}\n$meta"
                                setTextColor(FG)
                                textSize = 14f
                                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
                            })
                            addView(Button(this@MainActivity).apply {
                                text = "▲ $votes"
                                isAllCaps = false
                                setTextColor(if (upvoted.contains(item.id)) FG else MUTED)
                                background = rounded(if (upvoted.contains(item.id)) BORDER else CONTROL, 6, BORDER)
                                setOnClickListener {
                                    if (!upvoted.add(item.id)) upvoted.remove(item.id)
                                    prefs.edit().putStringSet("upvoted_ids", upvoted.toSet()).apply()
                                    switchTab("community")
                                }
                            })
                            addView(Button(this@MainActivity).apply {
                                text = "Download"
                                isAllCaps = false
                                setTextColor(FG)
                                background = rounded(CONTROL, 6, BORDER)
                                setOnClickListener {
                                    status.text = "Downloading ${item.title}…"
                                    io.execute {
                                        try {
                                            community.download(item, File(filesDir, "community"))
                                            runOnUiThread { status.text = "Downloaded ${item.title} to Library." }
                                        } catch (e: Exception) {
                                            runOnUiThread { status.text = "Download failed: ${e.message}" }
                                        }
                                    }
                                }
                            })
                        }
                        listBox.addView(row)
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    if (currentTab != "community") return@runOnUiThread
                    status.text = "Server unreachable: ${e.message}"
                }
            }
        }
    }

    private fun renderSettings() {
        content.addView(sectionLabel("Playback"))
        content.addView(toggleRow("Pause when covered", "pause_covered", true))
        content.addView(toggleRow("Pause on battery saver", "pause_battery", true))
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK_VIDEO && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            try {
                contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            } catch (_: SecurityException) {}
            prefs.edit().putString("video_uri", uri.toString()).apply()
        }
    }

    override fun onDestroy() {
        io.shutdownNow()
        super.onDestroy()
    }

    private fun primaryButton(label: String, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        setTextColor(BG)
        background = rounded(FG, 6)
        layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { bottomMargin = dp(10) }
        setOnClickListener { onClick() }
    }

    private fun ghostButton(label: String, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        setTextColor(FG)
        background = rounded(CONTROL, 6, BORDER)
        layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(6); bottomMargin = dp(10) }
        setOnClickListener { onClick() }
    }

    private fun cardRow(title: String, actionLabel: String, onAction: () -> Unit) =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(14), dp(12), dp(14), dp(12))
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(10) }

            addView(TextView(this@MainActivity).apply {
                text = title
                setTextColor(FG)
                textSize = 14f
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            })
            addView(Button(this@MainActivity).apply {
                text = actionLabel
                isAllCaps = false
                setTextColor(FG)
                background = rounded(CONTROL, 6, BORDER)
                setOnClickListener { onAction() }
            })
        }

    private fun toggleRow(label: String, key: String, defaultVal: Boolean) =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(14), dp(10), dp(14), dp(10))
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) }

            addView(TextView(this@MainActivity).apply {
                text = label
                setTextColor(FG)
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            })
            addView(Switch(this@MainActivity).apply {
                isChecked = prefs.getBoolean(key, defaultVal)
                setOnCheckedChangeListener { _, checked -> prefs.edit().putBoolean(key, checked).apply() }
            })
        }

    private fun sectionLabel(text: String) = TextView(this).apply {
        this.text = text
        setTextColor(MUTED)
        textSize = 13f
        setPadding(0, dp(14), 0, dp(8))
    }

    private fun rounded(fill: Int, radiusDp: Int, stroke: Int? = null) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = dp(radiusDp).toFloat()
        if (stroke != null) setStroke(1, stroke)
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    companion object {
        private const val REQ_PICK_VIDEO = 1001
        private val BG = Color.parseColor("#111113")
        private val SURFACE = Color.parseColor("#161618")
        private val CONTROL = Color.parseColor("#1E1E22")
        private val BORDER = Color.parseColor("#2A2A2E")
        private val FG = Color.parseColor("#F4F4F5")
        private val MUTED = Color.parseColor("#A1A1AA")
    }
}
