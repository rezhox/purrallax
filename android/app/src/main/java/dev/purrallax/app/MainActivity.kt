package dev.purrallax.app

import android.app.Activity
import android.app.Dialog
import android.app.WallpaperManager
import android.content.ComponentName
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.media.MediaMetadataRetriever
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.TextUtils
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import android.widget.VideoView
import java.io.File
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.concurrent.Executors

/** Native Android UI matching Purrallax desktop Studio (zero Compose/WebView). */
class MainActivity : Activity() {
    private val io = Executors.newFixedThreadPool(3)
    private val ui = Handler(Looper.getMainLooper())
    private val prefs by lazy { getSharedPreferences("purrallax", MODE_PRIVATE) }
    private val community by lazy {
        CommunityClient { "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json" }
    }
    private val thumbCache = mutableMapOf<String, Bitmap>()

    private lateinit var content: LinearLayout
    private lateinit var navButtons: Map<String, TextView>
    private var currentTab = "library"
    private var commKind = "all"
    private var commCompat = "mobile"
    private var commQuery = ""
    private var commRaw: List<CommunityWallpaper> = emptyList()
    private var commGridHolder: LinearLayout? = null
    private var commStatus: TextView? = null
    private var commLoader: LogoLoaderView? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.statusBarColor = BG
        window.navigationBarColor = SURFACE

        val overlay = FrameLayout(this).apply { setBackgroundColor(BG) }
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(BG)
        }

        // Brand header (matches desktop sidebar header)
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(16), dp(18), dp(12))
            addView(ImageView(this@MainActivity).apply {
                setImageResource(R.mipmap.ic_launcher)
                layoutParams = LinearLayout.LayoutParams(dp(28), dp(28)).apply { rightMargin = dp(10) }
            })
            addView(LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.VERTICAL
                addView(TextView(this@MainActivity).apply {
                    text = "Purrallax"
                    textSize = 17f
                    typeface = Typeface.DEFAULT_BOLD
                    setTextColor(FG)
                })
                addView(TextView(this@MainActivity).apply {
                    text = "Wallpaper Studio"
                    textSize = 11f
                    setTextColor(MUTED)
                })
            })
        }
        root.addView(header)

        val scroll = ScrollView(this).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
            isFillViewport = true
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(4), dp(16), dp(20))
        }
        scroll.addView(content)
        root.addView(scroll)

        // Bottom divider + 3-tab bar
        root.addView(View(this).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, 1)
            setBackgroundColor(BORDER)
        })
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(SURFACE)
            setPadding(dp(12), dp(8), dp(12), dp(10))
        }
        val tabs = mutableMapOf<String, TextView>()
        for ((key, label) in listOf("library" to "Library", "community" to "Community", "settings" to "Settings")) {
            val tv = TextView(this).apply {
                text = label
                textSize = 13f
                gravity = Gravity.CENTER
                setPadding(dp(10), dp(10), dp(10), dp(10))
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f).apply {
                    leftMargin = dp(4); rightMargin = dp(4)
                }
                setOnClickListener { switchTab(key) }
            }
            bar.addView(tv)
            tabs[key] = tv
        }
        navButtons = tabs
        root.addView(bar)
        overlay.addView(root, FrameLayout.LayoutParams(MATCH, MATCH))

        // Animated logo splash overlay
        val splash = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(BG)
            val loader = LogoLoaderView(this@MainActivity, dp(72), true).also { it.start() }
            addView(loader)
            addView(TextView(this@MainActivity).apply {
                text = "Purrallax"
                textSize = 16f
                typeface = Typeface.DEFAULT_BOLD
                setTextColor(FG)
                setPadding(0, dp(10), 0, 0)
            })
            ui.postDelayed({
                animate().alpha(0f).setDuration(220L).withEndAction {
                    loader.stop()
                    visibility = View.GONE
                }.start()
            }, 420L)
        }
        overlay.addView(splash, FrameLayout.LayoutParams(MATCH, MATCH))

        setContentView(overlay)
        switchTab("library")
    }

    private fun switchTab(tab: String) {
        currentTab = tab
        for ((k, tv) in navButtons) {
            val active = k == tab
            tv.setTextColor(if (active) FG else MUTED)
            tv.background = if (active) rounded(PILL, 8) else null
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
        val files = dir.listFiles()?.filter { it.isFile }?.sortedByDescending { it.lastModified() }.orEmpty()

        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(14) }
            addView(primaryButton("+ Add video", 1f) {
                startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    type = "video/*"
                }, REQ_PICK_VIDEO)
            })
            addView(View(this@MainActivity).apply { layoutParams = LinearLayout.LayoutParams(dp(10), 1) })
            addView(ghostButton("Apply active", 1f) { openLiveWallpaperPicker() })
        }
        content.addView(row)

        val section = TextView(this).apply {
            text = if (files.isEmpty()) "Library · 0 items" else "Library · ${files.size} items"
            setTextColor(MUTED)
            textSize = 12f
            setPadding(0, dp(2), 0, dp(10))
        }
        content.addView(section)

        if (files.isEmpty()) {
            content.addView(TextView(this).apply {
                text = "Tap + Add video or download from Community."
                setTextColor(MUTED)
                textSize = 13f
                setPadding(0, dp(24), 0, 0)
            })
            return
        }

        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        files.chunked(2).forEach { pair ->
            val r = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(12) }
            }
            for (col in 0..1) {
                if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                if (col < pair.size) {
                    val f = pair[col]
                    r.addView(buildLocalCard(f))
                } else {
                    r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
                }
            }
            grid.addView(r)
        }
        content.addView(grid)
    }

    private fun buildLocalCard(file: File): View {
        val activeUri = prefs.getString("video_uri", null)
        val isSel = activeUri == Uri.fromFile(file).toString()
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            setOnClickListener { showLocalPreviewDialog(file) }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 10, if (isSel) FG else BORDER)
            clipToOutline = true
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, dp(240))
        }
        frame.addView(img)
        card.addView(frame, LinearLayout.LayoutParams(MATCH, dp(240)))
        card.addView(TextView(this).apply {
            text = file.nameWithoutExtension
            setTextColor(FG)
            textSize = 13f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, 0)
        })
        loadLocalThumb(file, img)
        return card
    }

    private fun loadLocalThumb(file: File, img: ImageView) {
        val key = "local:${file.absolutePath}"
        thumbCache[key]?.let { img.setImageBitmap(it); return }
        io.execute {
            val bmp = try {
                val r = MediaMetadataRetriever()
                r.setDataSource(file.absolutePath)
                val b = r.getFrameAtTime(0L, MediaMetadataRetriever.OPTION_CLOSEST_SYNC)
                r.release()
                b
            } catch (_: Exception) {
                null
            }
            if (bmp != null) {
                thumbCache[key] = bmp
                ui.post { img.setImageBitmap(bmp) }
            }
        }
    }

    private fun showLocalPreviewDialog(file: File) {
        val dlg = Dialog(this)
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dlg.window?.setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))

        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 14, BORDER)
            setPadding(dp(16), dp(16), dp(16), dp(16))
        }
        val aspectBox = FrameLayout(this).apply {
            background = rounded(BG, 10, BORDER)
            clipToOutline = true
        }
        val dm = resources.displayMetrics
        val maxH = (dm.heightPixels * 0.50f).toInt()
        val video = VideoView(this).apply {
            setVideoURI(Uri.fromFile(file))
            setOnPreparedListener { mp ->
                mp.isLooping = true
                val vw = mp.videoWidth.coerceAtLeast(1)
                val vh = mp.videoHeight.coerceAtLeast(1)
                val targetW = (dm.widthPixels * 0.78f).toInt()
                val hByW = (targetW * vh / vw)
                val lp = aspectBox.layoutParams
                if (hByW > maxH) {
                    lp.height = maxH
                    lp.width = (maxH * vw / vh)
                } else {
                    lp.width = targetW
                    lp.height = hByW
                }
                aspectBox.layoutParams = lp
                start()
            }
        }
        aspectBox.addView(video, FrameLayout.LayoutParams(MATCH, MATCH, Gravity.CENTER))
        box.addView(aspectBox, LinearLayout.LayoutParams(dp(260), dp(360)).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(12)
        })
        box.addView(TextView(this).apply {
            text = file.nameWithoutExtension
            setTextColor(FG)
            textSize = 15f
            typeface = Typeface.DEFAULT_BOLD
            setPadding(0, 0, 0, dp(10))
        })
        box.addView(primaryButton("Use as live wallpaper", 0f) {
            prefs.edit().putString("video_uri", Uri.fromFile(file).toString()).apply()
            dlg.dismiss()
            openLiveWallpaperPicker()
        })
        dlg.setContentView(box)
        dlg.show()
    }

    private fun renderCommunity() {
        val search = EditText(this).apply {
            hint = "Search wallpapers"
            setHintTextColor(MUTED)
            setTextColor(FG)
            textSize = 13f
            setSingleLine(true)
            setText(commQuery)
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(12), dp(9), dp(12), dp(9))
            layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(10) }
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    commQuery = s?.toString()?.trim().orEmpty()
                    applyCommunityView()
                }
            })
        }
        content.addView(search)

        val filters = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(12) }
        }
        filters.addView(segmented(listOf("All" to "all", "Video" to "video", "Static" to "static"), commKind) {
            commKind = it; applyCommunityView()
        }, LinearLayout.LayoutParams(0, WRAP, 1f).apply { rightMargin = dp(8) })
        filters.addView(segmented(listOf("Mobile" to "mobile", "All sizes" to "all"), commCompat) {
            commCompat = it; applyCommunityView()
        }, LinearLayout.LayoutParams(0, WRAP, 1f))
        content.addView(filters)

        val loader = LogoLoaderView(this, dp(48), true).apply {
            layoutParams = LinearLayout.LayoutParams(dp(48), dp(48)).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                topMargin = dp(40)
            }
        }
        commLoader = loader
        content.addView(loader)

        val status = TextView(this).apply {
            setTextColor(MUTED)
            textSize = 13f
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, dp(10), 0, dp(12))
        }
        commStatus = status
        content.addView(status)

        val holder = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        commGridHolder = holder
        content.addView(holder)

        if (commRaw.isNotEmpty()) {
            loader.visibility = View.GONE
            applyCommunityView()
        } else {
            loader.start()
            status.text = "Loading wallpapers…"
            io.execute {
                try {
                    val items = community.list()
                    ui.post {
                        if (currentTab != "community") return@post
                        commRaw = items
                        loader.stop()
                        loader.visibility = View.GONE
                        applyCommunityView()
                    }
                } catch (e: Exception) {
                    ui.post {
                        if (currentTab != "community") return@post
                        loader.stop()
                        loader.visibility = View.GONE
                        status.text = "Feed unreachable: ${e.message}"
                    }
                }
            }
        }
    }

    private fun applyCommunityView() {
        val holder = commGridHolder ?: return
        val status = commStatus ?: return
        holder.removeAllViews()
        val upvoted = prefs.getStringSet("upvoted_ids", emptySet()).orEmpty()
        val q = commQuery.lowercase()
        val filtered = commRaw.filter {
            (commKind == "all" || it.kind == commKind) &&
                (q.isEmpty() || it.title.lowercase().contains(q) || it.author.lowercase().contains(q)) &&
                (commCompat == "all" || it.aspect == "portrait" || it.aspect == "square")
        }.sortedByDescending { it.upvotes + if (upvoted.contains(it.id)) 1 else 0 }

        status.text = when {
            commRaw.isEmpty() -> "No community wallpapers yet."
            filtered.isEmpty() -> "No mobile wallpapers match this filter."
            else -> ""
        }
        if (filtered.isEmpty()) return

        filtered.chunked(2).forEach { pair ->
            val r = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(14) }
            }
            for (col in 0..1) {
                if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                if (col < pair.size) r.addView(buildCommCard(pair[col], upvoted))
                else r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
            }
            holder.addView(r)
        }
    }

    private fun buildCommCard(item: CommunityWallpaper, upvoted: Set<String>): View {
        val isPortrait = item.aspect == "portrait"
        val thumbH = if (isPortrait) dp(250) else dp(112)
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            setOnClickListener { showCommunityPreviewDialog(item) }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 10, BORDER)
            clipToOutline = true
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, thumbH)
        }
        frame.addView(img)
        card.addView(frame, LinearLayout.LayoutParams(MATCH, thumbH))
        item.thumbUrl?.let { fetchBitmap(it, img) }

        val res = item.resLabel()
        card.addView(TextView(this).apply {
            text = item.title
            setTextColor(FG)
            textSize = 13f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, 0)
        })
        card.addView(TextView(this).apply {
            text = "@${item.author}" + if (res.isNotEmpty()) " · $res" else ""
            setTextColor(MUTED)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        val votes = item.upvotes + if (upvoted.contains(item.id)) 1 else 0
        val act = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, 0)
            addView(TextView(this@MainActivity).apply {
                text = "▲ $votes"
                textSize = 11f
                setTextColor(if (upvoted.contains(item.id)) FG else MUTED)
                background = rounded(if (upvoted.contains(item.id)) PILL else Color.TRANSPARENT, 6, BORDER)
                setPadding(dp(8), dp(4), dp(8), dp(4))
                setOnClickListener { toggleUpvote(item.id) }
            })
            addView(View(this@MainActivity).apply { layoutParams = LinearLayout.LayoutParams(dp(6), 1) })
            addView(TextView(this@MainActivity).apply {
                text = "Download"
                textSize = 11f
                setTextColor(FG)
                background = rounded(CONTROL, 6, BORDER)
                setPadding(dp(10), dp(4), dp(10), dp(4))
                setOnClickListener { downloadItem(item) }
            })
        }
        card.addView(act)
        return card
    }

    private fun showCommunityPreviewDialog(item: CommunityWallpaper) {
        val dlg = Dialog(this)
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dlg.window?.setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))

        val dm = resources.displayMetrics
        val iw = if (item.width > 0) item.width else if (item.aspect == "portrait") 720 else 1920
        val ih = if (item.height > 0) item.height else if (item.aspect == "portrait") 1280 else 1080
        val maxW = (dm.widthPixels * 0.80f).toInt()
        val maxH = (dm.heightPixels * 0.54f).toInt()
        var pw = maxW
        var ph = (maxW * ih / iw)
        if (ph > maxH) {
            ph = maxH
            pw = (maxH * iw / ih)
        }

        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 14, BORDER)
            setPadding(dp(16), dp(16), dp(16), dp(16))
        }
        val frame = FrameLayout(this).apply {
            background = rounded(BG, 10, BORDER)
            clipToOutline = true
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
        }
        frame.addView(img)
        box.addView(frame, LinearLayout.LayoutParams(pw, ph).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(12)
        })
        item.thumbUrl?.let { fetchBitmap(it, img) }

        var animRunning = true
        var animIdx = 0
        val spriteFrames = mutableListOf<Bitmap>()
        val step = object : Runnable {
            override fun run() {
                if (!animRunning || spriteFrames.isEmpty()) return
                img.setImageBitmap(spriteFrames[animIdx % spriteFrames.size])
                animIdx++
                ui.postDelayed(this, 125L)
            }
        }
        dlg.setOnDismissListener {
            animRunning = false
            ui.removeCallbacks(step)
        }
        if (item.kind == "video" && !item.previewUrl.isNullOrBlank()) {
            val count = if (item.previewFrames > 0) item.previewFrames else 12
            io.execute {
                val bmp = downloadBitmap(item.previewUrl)
                if (bmp != null) {
                    val fw = bmp.width / count
                    if (fw > 0 && bmp.height > 0) {
                        val list = (0 until count).map { i -> Bitmap.createBitmap(bmp, i * fw, 0, fw, bmp.height) }
                        ui.post {
                            if (!animRunning) return@post
                            spriteFrames.addAll(list)
                            ui.post(step)
                        }
                    }
                }
            }
        }

        val res = item.resLabel()
        box.addView(TextView(this).apply {
            text = item.title
            setTextColor(FG)
            textSize = 15f
            typeface = Typeface.DEFAULT_BOLD
        })
        box.addView(TextView(this).apply {
            text = "@${item.author} · ${item.kind}" + if (res.isNotEmpty()) " · $res" else ""
            setTextColor(MUTED)
            textSize = 12f
            setPadding(0, dp(2), 0, dp(12))
        })
        box.addView(primaryButton("Download to Library", 0f) {
            downloadItem(item)
            dlg.dismiss()
        })
        dlg.setContentView(box)
        dlg.show()
    }

    private fun toggleUpvote(id: String) {
        val set = prefs.getStringSet("upvoted_ids", emptySet())?.toMutableSet() ?: mutableSetOf()
        if (!set.add(id)) set.remove(id)
        prefs.edit().putStringSet("upvoted_ids", set).apply()
        applyCommunityView()
    }

    private fun downloadItem(item: CommunityWallpaper) {
        Toast.makeText(this, "Downloading ${item.title}…", Toast.LENGTH_SHORT).show()
        io.execute {
            try {
                val f = community.download(item, File(filesDir, "community"))
                prefs.edit().putString("video_uri", Uri.fromFile(f).toString()).apply()
                ui.post {
                    Toast.makeText(this, "Saved ${item.title} to Library", Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                ui.post { Toast.makeText(this, "Failed: ${e.message}", Toast.LENGTH_SHORT).show() }
            }
        }
    }

    private fun fetchBitmap(url: String, img: ImageView) {
        thumbCache[url]?.let { img.setImageBitmap(it); return }
        io.execute {
            val bmp = downloadBitmap(url)
            if (bmp != null) {
                thumbCache[url] = bmp
                ui.post { img.setImageBitmap(bmp) }
            }
        }
    }

    private fun downloadBitmap(url: String): Bitmap? {
        val key = MessageDigest.getInstance("SHA-256").digest(url.toByteArray()).joinToString("") { "%02x".format(it) }.take(16)
        val f = File(cacheDir, "img_$key.jpg")
        if (f.isFile) {
            BitmapFactory.decodeFile(f.absolutePath)?.let { return it }
        }
        return try {
            val c = URL(url).openConnection() as HttpURLConnection
            c.connectTimeout = 5000
            c.readTimeout = 10000
            val bytes = c.inputStream.readBytes()
            c.disconnect()
            FileOutputStream(f).use { it.write(bytes) }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
        } catch (_: Exception) {
            null
        }
    }

    private fun renderSettings() {
        content.addView(sectionLabel("Playback"))
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 10, BORDER)
        }
        card.addView(toggleRow("Pause when covered", "pause_covered", true))
        card.addView(divider())
        card.addView(toggleRow("Pause on battery saver", "pause_battery", true))
        card.addView(divider())
        val fpsRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(12), dp(14), dp(12))
            addView(TextView(this@MainActivity).apply {
                text = "Frame rate cap"
                setTextColor(FG)
                textSize = 13f
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            })
            val cur = prefs.getString("fps_cap", "30") ?: "30"
            addView(segmented(listOf("24" to "24", "30" to "30", "60" to "60", "Auto" to "Auto"), cur) {
                prefs.edit().putString("fps_cap", it).apply()
            })
        }
        card.addView(fpsRow)
        content.addView(card)

        content.addView(sectionLabel("Storage"))
        content.addView(ghostButton("Clear thumbnail cache", 0f) {
            cacheDir.listFiles()?.forEach { it.delete() }
            thumbCache.clear()
            Toast.makeText(this, "Cache cleared", Toast.LENGTH_SHORT).show()
        })
    }

    private fun openLiveWallpaperPicker() {
        startActivity(Intent(WallpaperManager.ACTION_CHANGE_LIVE_WALLPAPER).apply {
            putExtra(
                WallpaperManager.EXTRA_LIVE_WALLPAPER_COMPONENT,
                ComponentName(this@MainActivity, PurrallaxWallpaperService::class.java),
            )
        })
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK_VIDEO && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            try {
                contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            } catch (_: SecurityException) {}
            prefs.edit().putString("video_uri", uri.toString()).apply()
            openLiveWallpaperPicker()
        }
    }

    override fun onDestroy() {
        io.shutdownNow()
        super.onDestroy()
    }

    private fun segmented(opts: List<Pair<String, String>>, active: String, onPick: (String) -> Unit): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(2), dp(2), dp(2), dp(2))
        }
        var cur = active
        val views = mutableListOf<Pair<String, TextView>>()
        for ((label, value) in opts) {
            val tv = TextView(this).apply {
                text = label
                textSize = 11f
                gravity = Gravity.CENTER
                setPadding(dp(9), dp(6), dp(9), dp(6))
                layoutParams = LinearLayout.LayoutParams(WRAP, WRAP)
                setOnClickListener {
                    cur = value
                    for ((v, t) in views) {
                        t.setTextColor(if (v == cur) FG else MUTED)
                        t.background = if (v == cur) rounded(PILL, 6) else null
                    }
                    onPick(value)
                }
            }
            views.add(value to tv)
            tv.setTextColor(if (value == cur) FG else MUTED)
            tv.background = if (value == cur) rounded(PILL, 6) else null
            bar.addView(tv)
        }
        return bar
    }

    private fun primaryButton(label: String, weight: Float, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        textSize = 13f
        typeface = Typeface.DEFAULT_BOLD
        setTextColor(BG)
        background = rounded(FG, 8)
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(42), weight)
        else LinearLayout.LayoutParams(MATCH, dp(42))
        setOnClickListener { onClick() }
    }

    private fun ghostButton(label: String, weight: Float, onClick: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        textSize = 13f
        setTextColor(FG)
        background = rounded(CONTROL, 8, BORDER)
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(42), weight)
        else LinearLayout.LayoutParams(MATCH, dp(42))
        setOnClickListener { onClick() }
    }

    private fun toggleRow(label: String, key: String, defaultVal: Boolean) =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(12), dp(14), dp(12))
            addView(TextView(this@MainActivity).apply {
                text = label
                setTextColor(FG)
                textSize = 13f
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            })
            addView(Switch(this@MainActivity).apply {
                isChecked = prefs.getBoolean(key, defaultVal)
                setOnCheckedChangeListener { _, checked -> prefs.edit().putBoolean(key, checked).apply() }
            })
        }

    private fun divider() = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, 1).apply {
            leftMargin = dp(14); rightMargin = dp(14)
        }
        setBackgroundColor(BORDER)
    }

    private fun sectionLabel(text: String) = TextView(this).apply {
        this.text = text
        setTextColor(MUTED)
        textSize = 12f
        setPadding(0, dp(10), 0, dp(8))
    }

    private fun rounded(fill: Int, radiusDp: Int, stroke: Int? = null) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = dp(radiusDp).toFloat()
        if (stroke != null) setStroke(1, stroke)
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    companion object {
        private const val MATCH = ViewGroup.LayoutParams.MATCH_PARENT
        private const val WRAP = ViewGroup.LayoutParams.WRAP_CONTENT
        private const val REQ_PICK_VIDEO = 1001
        private val BG = Color.parseColor("#131315")
        private val SURFACE = Color.parseColor("#1b1b1d")
        private val CARD = Color.parseColor("#201f21")
        private val CONTROL = Color.parseColor("#232326")
        private val PILL = Color.parseColor("#2a2a2c")
        private val BORDER = Color.parseColor("#2a2a2c")
        private val FG = Color.parseColor("#f4f4f5")
        private val MUTED = Color.parseColor("#8e9193")
    }
}
