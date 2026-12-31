package dev.purrallax.app

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.app.Activity
import android.app.Dialog
import android.app.WallpaperManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Outline
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.RenderEffect
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.media.MediaMetadataRetriever
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.TextUtils
import android.text.TextWatcher
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewOutlineProvider
import android.view.Window
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.animation.DecelerateInterpolator
import android.view.animation.OvershootInterpolator
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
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
    private val aspectCache = mutableMapOf<String, Pair<Int, Int>>()

    private lateinit var content: LinearLayout
    private lateinit var scroll: ScrollView
    private lateinit var headerContainer: FrameLayout
    private lateinit var headerBlur: FrostedBlurView
    private lateinit var headerDivider: View
    private lateinit var headerAddBtn: TextView
    private lateinit var pillWrapper: FrameLayout
    private lateinit var pillBlur: FrostedBlurView
    private lateinit var pillBubble: View
    private lateinit var tabRow: LinearLayout
    private lateinit var navItems: Map<String, Pair<LinearLayout, Pair<NavIconView, TextView>>>
    private val tabKeys = listOf("library", "community", "settings")
    private var topInsetPx = 0
    private var bottomInsetPx = 0
    private var leftInsetPx = 0
    private var rightInsetPx = 0
    private var currentTab = "library"
    private var bubblePositioned = false
    private var selectedFile: File? = null
    private var heroVideoView: VideoView? = null
    private var pendingApplyUri: String? = null
    private var awaitingPickerResult = false

    private var commKind = "all"
    private var commCompat = "mobile"
    private var commQuery = ""
    private var commRaw: List<CommunityWallpaper> = emptyList()
    private var commGridHolder: LinearLayout? = null
    private var commStatus: TextView? = null
    private var commLoader: LogoLoaderView? = null
    private val downloadingIds = mutableSetOf<String>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val overlay = FrameLayout(this).apply { setBackgroundColor(BG) }
        val root = FrameLayout(this).apply { setBackgroundColor(BG) }

        // Scrollable content fills behind BOTH the frosted header and floating pill navbar
        scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipToPadding = false
            overScrollMode = View.OVER_SCROLL_ALWAYS
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(74), dp(16), dp(112))
        }
        scroll.addView(content)
        root.addView(scroll, FrameLayout.LayoutParams(MATCH, MATCH))

        // Top header with scroll-triggered frosted blur backdrop
        headerContainer = FrameLayout(this)
        headerBlur = FrostedBlurView(this, scroll, Color.parseColor("#A6131315")).apply {
            alpha = 0f
        }
        headerContainer.addView(headerBlur, FrameLayout.LayoutParams(MATCH, MATCH))

        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(12), dp(18), dp(12))
            addView(ImageView(this@MainActivity).apply {
                setImageResource(R.mipmap.ic_launcher)
                layoutParams = LinearLayout.LayoutParams(dp(26), dp(26)).apply { rightMargin = dp(10) }
            })
            addView(LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
                addView(TextView(this@MainActivity).apply {
                    text = "Purrallax"
                    textSize = 15f
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    setTextColor(FG)
                })
                addView(TextView(this@MainActivity).apply {
                    text = "Wallpaper Studio"
                    textSize = 11f
                    setTextColor(MUTED)
                })
            })
            headerAddBtn = addButton("+ Add") {
                startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    type = "video/*"
                }, REQ_PICK_VIDEO)
            }
            addView(headerAddBtn)
        }
        headerContainer.addView(header, FrameLayout.LayoutParams(MATCH, WRAP))

        headerDivider = View(this).apply {
            setBackgroundColor(Color.parseColor("#24FFFFFF"))
            alpha = 0f
        }
        headerContainer.addView(headerDivider, FrameLayout.LayoutParams(MATCH, 1, Gravity.BOTTOM))
        root.addView(headerContainer, FrameLayout.LayoutParams(MATCH, WRAP, Gravity.TOP))

        // Floating frosted pill navbar with iOS liquid-glass sliding bubble indicator
        pillWrapper = FrameLayout(this).apply {
            clipToOutline = true
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    val r = view.height / 2f
                    outline.setRoundRect(0, 0, view.width, view.height, r)
                }
            }
            elevation = dp(10).toFloat()
        }
        pillBlur = FrostedBlurView(this, scroll, Color.parseColor("#B81B1B1D"))
        pillWrapper.addView(pillBlur, FrameLayout.LayoutParams(MATCH, MATCH))

        // Subtle glass rim + top specular sheen
        pillWrapper.addView(View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(Color.parseColor("#24FFFFFF"), Color.parseColor("#08FFFFFF"), Color.parseColor("#10000000")),
            ).apply {
                cornerRadius = dp(999).toFloat()
                setStroke(dp(1), Color.parseColor("#2EFFFFFF"))
            }
        }, FrameLayout.LayoutParams(MATCH, MATCH))

        val pillContent = FrameLayout(this).apply {
            setPadding(dp(5), dp(5), dp(5), dp(5))
        }
        // Sliding liquid-glass bubble indicator behind active tab
        pillBubble = View(this).apply {
            background = GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                intArrayOf(Color.parseColor("#38FFFFFF"), Color.parseColor("#22FFFFFF")),
            ).apply {
                cornerRadius = dp(999).toFloat()
                setStroke(dp(1), Color.parseColor("#44FFFFFF"))
            }
            visibility = View.INVISIBLE
        }
        pillContent.addView(pillBubble, FrameLayout.LayoutParams(dp(96), MATCH, Gravity.START or Gravity.CENTER_VERTICAL))

        tabRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val items = mutableMapOf<String, Pair<LinearLayout, Pair<NavIconView, TextView>>>()
        for ((key, label) in listOf("library" to "Library", "community" to "Community", "settings" to "Settings")) {
            val icon = NavIconView(this, key)
            val tv = TextView(this).apply {
                text = label
                textSize = 10.5f
                gravity = Gravity.CENTER
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(0, dp(2), 0, 0)
            }
            val item = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                setPadding(dp(6), dp(8), dp(6), dp(8))
                layoutParams = LinearLayout.LayoutParams(0, MATCH, 1f)
                addView(icon, LinearLayout.LayoutParams(dp(18), dp(18)))
                addView(tv, LinearLayout.LayoutParams(WRAP, WRAP))
                setOnClickListener { switchTab(key) }
            }
            tabRow.addView(item)
            items[key] = item to (icon to tv)
        }
        navItems = items
        pillContent.addView(tabRow, FrameLayout.LayoutParams(MATCH, MATCH))
        pillWrapper.addView(pillContent, FrameLayout.LayoutParams(MATCH, MATCH))

        val pillLp = FrameLayout.LayoutParams(MATCH, dp(64), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
            leftMargin = dp(20)
            rightMargin = dp(20)
            bottomMargin = dp(14)
        }
        root.addView(pillWrapper, pillLp)

        // Update frosted blur backdrops and header scroll frosting in real time
        scroll.setOnScrollChangeListener { _, _, scrollY, _, _ ->
            val p = (scrollY.toFloat() / dp(36)).coerceIn(0f, 1f)
            headerBlur.alpha = p
            headerDivider.alpha = p
            headerBlur.refresh()
            pillBlur.refresh()
        }

        // Respect Android 15+ edge-to-edge status bar, display cutout, and gesture navigation bar
        root.setOnApplyWindowInsetsListener { _, insets ->
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val sys = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                topInsetPx = sys.top
                bottomInsetPx = sys.bottom
                leftInsetPx = sys.left
                rightInsetPx = sys.right
            } else {
                @Suppress("DEPRECATION")
                topInsetPx = insets.systemWindowInsetTop
                @Suppress("DEPRECATION")
                bottomInsetPx = insets.systemWindowInsetBottom
                @Suppress("DEPRECATION")
                leftInsetPx = insets.systemWindowInsetLeft
                @Suppress("DEPRECATION")
                rightInsetPx = insets.systemWindowInsetRight
            }
            header.setPadding(dp(18) + leftInsetPx, dp(12) + topInsetPx, dp(18) + rightInsetPx, dp(12))
            content.setPadding(dp(16) + leftInsetPx, topInsetPx + dp(70), dp(16) + rightInsetPx, bottomInsetPx + dp(104))
            val lp = pillWrapper.layoutParams as FrameLayout.LayoutParams
            lp.leftMargin = dp(20) + leftInsetPx
            lp.rightMargin = dp(20) + rightInsetPx
            lp.bottomMargin = dp(14) + bottomInsetPx
            pillWrapper.layoutParams = lp
            refreshBlurs()
            insets
        }

        overlay.addView(root, FrameLayout.LayoutParams(MATCH, MATCH))

        // Animated logo splash overlay matching Linux PurrallaxLogoLoader (held for ~2 full wave cycles)
        val splash = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(BG)
            elevation = dp(32).toFloat()
            isClickable = true
            isFocusable = true
            val loader = LogoLoaderView(this@MainActivity, dp(72), true)
            addView(loader, LinearLayout.LayoutParams(dp(72), dp(72)))
            addView(TextView(this@MainActivity).apply {
                text = "Purrallax"
                textSize = 16f
                gravity = Gravity.CENTER
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(FG)
                setPadding(0, dp(12), 0, 0)
            }, LinearLayout.LayoutParams(WRAP, WRAP))
            post { loader.start() }
            ui.postDelayed({
                animate()
                    .alpha(0f)
                    .scaleX(1.03f)
                    .scaleY(1.03f)
                    .setDuration(260L)
                    .setInterpolator(DecelerateInterpolator())
                    .withEndAction {
                        loader.stop()
                        visibility = View.GONE
                    }.start()
            }, 1080L)
        }
        overlay.addView(splash, FrameLayout.LayoutParams(MATCH, MATCH))

        setContentView(overlay)
        configureSystemBars()
        root.requestApplyInsets()
        syncAppliedStatus(showToast = false)
        switchTab("library")
    }

    private fun refreshBlurs() {
        headerContainer.post {
            headerBlur.refresh()
            pillBlur.refresh()
        }
    }

    private fun animatePillBubble(tab: String, animate: Boolean) {
        val idx = tabKeys.indexOf(tab).coerceAtLeast(0)
        tabRow.post {
            val totalW = tabRow.width
            val rowH = tabRow.height
            if (totalW <= 0 || rowH <= 0) return@post
            val slotW = totalW.toFloat() / tabKeys.size
            val lp = pillBubble.layoutParams as FrameLayout.LayoutParams
            lp.width = slotW.toInt()
            lp.height = rowH
            pillBubble.layoutParams = lp
            pillBubble.visibility = View.VISIBLE
            val targetX = idx * slotW
            if (!animate || !bubblePositioned) {
                pillBubble.translationX = targetX
                pillBubble.scaleX = 1f
                pillBubble.scaleY = 1f
                bubblePositioned = true
            } else {
                pillBubble.animate().cancel()
                val startX = pillBubble.translationX
                pillBubble.animate()
                    .scaleX(1.08f)
                    .scaleY(0.93f)
                    .setDuration(135L)
                    .setInterpolator(DecelerateInterpolator())
                    .withEndAction {
                        pillBubble.animate()
                            .scaleX(1f)
                            .scaleY(1f)
                            .setDuration(190L)
                            .setInterpolator(OvershootInterpolator(1.25f))
                            .start()
                    }
                    .start()
                // Smooth liquid-glass spring slide across tabs
                ValueAnimator.ofFloat(startX, targetX).apply {
                    duration = 300L
                    interpolator = OvershootInterpolator(0.95f)
                    addUpdateListener { pillBubble.translationX = it.animatedValue as Float }
                    start()
                }
            }
        }
    }

    private fun configureSystemBars() {
        @Suppress("DEPRECATION")
        window.statusBarColor = Color.TRANSPARENT
        @Suppress("DEPRECATION")
        window.navigationBarColor = Color.TRANSPARENT
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.decorView.post {
                window.insetsController?.setSystemBarsAppearance(
                    0,
                    WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS or
                        WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS,
                )
            }
        }
    }

    override fun onResume() {
        super.onResume()
        if (awaitingPickerResult) {
            awaitingPickerResult = false
            syncAppliedStatus(showToast = true)
        } else {
            syncAppliedStatus(showToast = false)
        }
        if (currentTab == "library") {
            heroVideoView?.let { v ->
                try { v.start() } catch (_: Exception) {}
            }
        }
    }

    override fun onPause() {
        heroVideoView?.let { v ->
            try { v.pause() } catch (_: Exception) {}
        }
        super.onPause()
    }

    private fun isPurrallaxActive(): Boolean {
        val info = WallpaperManager.getInstance(this).wallpaperInfo ?: return false
        return info.packageName == packageName &&
            info.serviceName == PurrallaxWallpaperService::class.java.name
    }

    private fun syncAppliedStatus(showToast: Boolean) {
        val active = isPurrallaxActive()
        val pending = pendingApplyUri
        if (active && !pending.isNullOrBlank()) {
            prefs.edit().putString("applied_uri", pending).putString("video_uri", pending).apply()
            pendingApplyUri = null
            if (showToast) Toast.makeText(this, "Wallpaper applied", Toast.LENGTH_SHORT).show()
            if (currentTab == "library") renderLibrary()
        } else if (!active) {
            if (!prefs.getString("applied_uri", null).isNullOrBlank()) {
                prefs.edit().remove("applied_uri").apply()
            }
            if (!pending.isNullOrBlank() && showToast) {
                pendingApplyUri = null
                Toast.makeText(this, "Not applied — live wallpaper was not set", Toast.LENGTH_SHORT).show()
            }
            if (showToast && currentTab == "library") renderLibrary()
        }
    }

    private fun stopHeroVideo() {
        heroVideoView?.let { v ->
            try { v.stopPlayback() } catch (_: Exception) {}
        }
        heroVideoView = null
    }

    private fun switchTab(tab: String) {
        stopHeroVideo()
        val firstBuild = !bubblePositioned
        currentTab = tab
        headerAddBtn.visibility = if (tab == "library") View.VISIBLE else View.GONE
        for ((k, pair) in navItems) {
            val active = k == tab
            val (_, iconLabel) = pair
            val (icon, tv) = iconLabel
            icon.setActive(active)
            tv.setTextColor(if (active) WHITE else MUTED)
        }
        animatePillBubble(tab, animate = !firstBuild)
        scroll.scrollTo(0, 0)
        headerBlur.alpha = 0f
        headerDivider.alpha = 0f
        content.removeAllViews()
        when (tab) {
            "library" -> renderLibrary()
            "community" -> renderCommunity()
            "settings" -> renderSettings()
        }
        refreshBlurs()
    }

    private fun libraryFiles(): List<File> {
        val dir = File(filesDir, "community")
        return dir.listFiles()?.filter { it.isFile }?.sortedByDescending { it.lastModified() }.orEmpty()
    }

    private fun renderLibrary() {
        stopHeroVideo()
        content.removeAllViews()
        val files = libraryFiles()

        // Ensure a valid selection when Library is non-empty
        if (files.isEmpty()) {
            selectedFile = null
        } else if (selectedFile == null || files.none { it.absolutePath == selectedFile?.absolutePath }) {
            val applied = prefs.getString("applied_uri", null)
            selectedFile = files.firstOrNull { Uri.fromFile(it).toString() == applied } ?: files.first()
        }

        if (files.isEmpty()) {
            val empty = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
                setPadding(dp(24), dp(48), dp(24), dp(48))
                addView(TextView(this@MainActivity).apply {
                    text = "No wallpapers yet"
                    textSize = 15f
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    setTextColor(FG)
                    gravity = Gravity.CENTER
                })
                addView(TextView(this@MainActivity).apply {
                    text = "Tap + Add or download from Community."
                    textSize = 13f
                    setTextColor(MUTED)
                    gravity = Gravity.CENTER
                    setPadding(0, dp(6), 0, dp(18))
                })
                addView(secondaryButton("Browse Community", 0f) { switchTab("community") }.apply {
                    layoutParams = LinearLayout.LayoutParams(WRAP, dp(36))
                    setPadding(dp(16), 0, dp(16), 0)
                })
            }
            content.addView(empty)
            return
        }

        // Selected Wallpaper Hero (mirrors Linux inspector & Stitch mobile mock — zero redundant Apply buttons)
        val sel = selectedFile ?: files.first()
        val selUri = Uri.fromFile(sel).toString()
        val isServiceActive = isPurrallaxActive()
        val appliedUri = prefs.getString("applied_uri", null)
        val isApplied = isServiceActive && appliedUri == selUri
        content.addView(buildHeroCard(sel, isApplied, isServiceActive))

        // Library section header + 2-col aspect-accurate grid
        val hdr = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(18), 0, dp(10))
            addView(TextView(this@MainActivity).apply {
                text = "Library"
                textSize = 13f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(Color.parseColor("#c4c7c9"))
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            })
            addView(TextView(this@MainActivity).apply {
                text = if (files.size == 1) "1 item" else "${files.size} items"
                textSize = 12f
                setTextColor(MUTED)
            })
        }
        content.addView(hdr)

        val portraitFiles = files.filter { isPortraitFile(it) }
        val landscapeFiles = files.filter { !isPortraitFile(it) }
        if (landscapeFiles.isNotEmpty() && portraitFiles.isNotEmpty()) {
            content.addView(sectionLabel("Desktop"))
            addLocalGrid(landscapeFiles, portrait = false)
            content.addView(sectionLabel("Mobile"))
            addLocalGrid(portraitFiles, portrait = true)
        } else if (portraitFiles.isNotEmpty()) {
            addLocalGrid(portraitFiles, portrait = true)
        } else {
            addLocalGrid(landscapeFiles, portrait = false)
        }
    }

    private fun buildHeroCard(file: File, isApplied: Boolean, isServiceActive: Boolean): View {
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(14), dp(14), dp(14), dp(14))
        }

        val (vw, vh) = getVideoDimensions(file)
        val isPortrait = vh > vw
        val boxH = if (isPortrait) dp(290) else dp(180)
        val previewBox = FrameLayout(this).apply {
            background = rounded(BG, 8, BORDER)
            clipToOutline = true
        }
        val thumb = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
        }
        val video = VideoView(this).apply {
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH, Gravity.CENTER)
            alpha = 0f
            setVideoURI(Uri.fromFile(file))
            setOnPreparedListener { mp ->
                mp.isLooping = true
                mp.setVolume(0f, 0f)
                val pw = mp.videoWidth.coerceAtLeast(1)
                val ph = mp.videoHeight.coerceAtLeast(1)
                val parentW = previewBox.width.takeIf { it > 0 } ?: (resources.displayMetrics.widthPixels - dp(60))
                val fitScale = minOf(parentW.toFloat() / pw, boxH.toFloat() / ph)
                layoutParams = FrameLayout.LayoutParams(
                    (pw * fitScale).toInt().coerceAtLeast(1),
                    (ph * fitScale).toInt().coerceAtLeast(1),
                    Gravity.CENTER,
                )
                start()
                animate().alpha(1f).setDuration(180L).start()
            }
            setOnErrorListener { _, _, _ -> true }
        }
        heroVideoView = video
        previewBox.addView(thumb)
        previewBox.addView(video)
        loadLocalThumb(file, thumb)
        card.addView(previewBox, LinearLayout.LayoutParams(MATCH, boxH).apply { bottomMargin = dp(12) })

        // Title + real status line
        card.addView(TextView(this).apply {
            text = file.nameWithoutExtension
            textSize = 15f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            setTextColor(FG)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        val statusText = when {
            isApplied -> "Video · Active on home screen"
            isServiceActive -> "Video · Not applied"
            else -> "Video · Live wallpaper not set"
        }
        card.addView(TextView(this).apply {
            text = statusText
            textSize = 12f
            setTextColor(if (isApplied) FG else MUTED)
            setPadding(0, dp(2), 0, dp(12))
        })

        // Single primary Apply / Applied button + subtle Remove
        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(primaryButton(if (isApplied) "Applied" else "Apply", 1f, enabled = !isApplied) {
                applyWallpaperUri(Uri.fromFile(file).toString())
            })
            addView(View(this@MainActivity).apply { layoutParams = LinearLayout.LayoutParams(dp(8), 1) })
            addView(dangerButton("Remove") {
                val removedUri = Uri.fromFile(file).toString()
                file.delete()
                if (prefs.getString("video_uri", null) == removedUri) {
                    prefs.edit().remove("video_uri").apply()
                }
                if (prefs.getString("applied_uri", null) == removedUri) {
                    prefs.edit().remove("applied_uri").apply()
                }
                selectedFile = null
                renderLibrary()
                Toast.makeText(this@MainActivity, "Removed", Toast.LENGTH_SHORT).show()
            })
        }
        card.addView(actions)
        return card
    }

    private fun addLocalGrid(files: List<File>, portrait: Boolean) {
        val thumbH = if (portrait) dp(250) else dp(112)
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        files.chunked(2).forEach { pair ->
            val r = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(14) }
            }
            for (col in 0..1) {
                if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                if (col < pair.size) r.addView(buildLocalCard(pair[col], thumbH))
                else r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
            }
            grid.addView(r)
        }
        content.addView(grid)
    }

    private fun buildLocalCard(file: File, thumbH: Int): View {
        val isSel = selectedFile?.absolutePath == file.absolutePath
        val isApplied = isPurrallaxActive() && prefs.getString("applied_uri", null) == Uri.fromFile(file).toString()
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            attachPressScale(this)
            setOnClickListener {
                selectedFile = file
                renderLibrary()
            }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 8, if (isSel) FG else BORDER)
            clipToOutline = true
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, thumbH)
        }
        frame.addView(img)
        card.addView(frame, LinearLayout.LayoutParams(MATCH, thumbH))
        card.addView(TextView(this).apply {
            text = file.nameWithoutExtension
            setTextColor(FG)
            textSize = 13f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(6), 0, 0)
        })
        card.addView(TextView(this).apply {
            text = if (isApplied) "Active" else "Video"
            setTextColor(if (isApplied) FG else MUTED)
            textSize = 11f
        })
        loadLocalThumb(file, img)
        return card
    }

    private fun getVideoDimensions(file: File): Pair<Int, Int> {
        val key = "${file.absolutePath}:${file.lastModified()}"
        aspectCache[key]?.let { return it }
        val dims = try {
            val r = MediaMetadataRetriever()
            r.setDataSource(file.absolutePath)
            var w = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH)?.toIntOrNull() ?: 720
            var h = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT)?.toIntOrNull() ?: 1280
            val rot = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_ROTATION)?.toIntOrNull() ?: 0
            r.release()
            if (rot == 90 || rot == 270) h to w else w to h
        } catch (_: Exception) {
            720 to 1280
        }
        aspectCache[key] = dims
        return dims
    }

    private fun isPortraitFile(file: File): Boolean {
        val (w, h) = getVideoDimensions(file)
        return h > w * 1.15f
    }

    private fun loadLocalThumb(file: File, img: ImageView) {
        val key = "local:${file.absolutePath}:${file.lastModified()}"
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

    private fun applyWallpaperUri(uri: String) {
        prefs.edit().putString("video_uri", uri).apply()
        if (isPurrallaxActive()) {
            prefs.edit().putString("applied_uri", uri).apply()
            Toast.makeText(this, "Wallpaper applied", Toast.LENGTH_SHORT).show()
            renderLibrary()
            return
        }
        pendingApplyUri = uri
        awaitingPickerResult = true
        try {
            startActivityForResult(
                Intent(WallpaperManager.ACTION_CHANGE_LIVE_WALLPAPER).apply {
                    putExtra(
                        WallpaperManager.EXTRA_LIVE_WALLPAPER_COMPONENT,
                        ComponentName(this@MainActivity, PurrallaxWallpaperService::class.java),
                    )
                },
                REQ_SET_WALLPAPER,
            )
        } catch (_: Exception) {
            awaitingPickerResult = false
            pendingApplyUri = null
            Toast.makeText(this, "Live wallpaper picker unavailable on this device", Toast.LENGTH_SHORT).show()
        }
    }

    private fun renderCommunity() {
        val search = EditText(this).apply {
            hint = "Search wallpapers"
            setHintTextColor(MUTED)
            setTextColor(FG)
            textSize = 13f
            setSingleLine(true)
            setText(commQuery)
            background = rounded(SURFACE, 6, BORDER)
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
        filters.addView(
            segmented(listOf("All" to "all", "Video" to "video", "Static" to "static"), commKind) {
                commKind = it; applyCommunityView()
            },
            LinearLayout.LayoutParams(0, WRAP, 1f).apply { rightMargin = dp(8) },
        )
        filters.addView(
            segmented(listOf("Mobile" to "mobile", "All sizes" to "all"), commCompat) {
                commCompat = it; applyCommunityView()
            },
            LinearLayout.LayoutParams(0, WRAP, 1f),
        )
        content.addView(filters)

        val loader = LogoLoaderView(this, dp(48), true).apply {
            layoutParams = LinearLayout.LayoutParams(dp(48), dp(48)).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                topMargin = dp(36)
            }
        }
        commLoader = loader
        content.addView(loader)

        val status = TextView(this).apply {
            setTextColor(MUTED)
            textSize = 13f
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(0, dp(10), 0, dp(10))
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
            val fetchStart = System.currentTimeMillis()
            loader.start()
            status.text = "Loading wallpapers…"
            io.execute {
                try {
                    val items = community.list()
                    val waitMs = (600L - (System.currentTimeMillis() - fetchStart)).coerceAtLeast(0L)
                    ui.postDelayed({
                        if (currentTab != "community") return@postDelayed
                        commRaw = items
                        loader.stop()
                        loader.visibility = View.GONE
                        applyCommunityView()
                        refreshBlurs()
                    }, waitMs)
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

    private fun isDownloaded(item: CommunityWallpaper): Boolean {
        return File(File(filesDir, "community"), item.mediaFilename).isFile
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
            filtered.isEmpty() -> "No wallpapers match this filter."
            else -> ""
        }
        status.visibility = if (status.text.isEmpty()) View.GONE else View.VISIBLE
        if (filtered.isEmpty()) return

        val mobileItems = filtered.filter { it.aspect == "portrait" }
        val desktopItems = filtered.filter { it.aspect != "portrait" }
        val showHeaders = mobileItems.isNotEmpty() && desktopItems.isNotEmpty()

        fun addGroup(label: String, list: List<CommunityWallpaper>, portrait: Boolean) {
            if (list.isEmpty()) return
            if (showHeaders) holder.addView(sectionLabel(label))
            list.chunked(2).forEach { pair ->
                val r = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(16) }
                }
                for (col in 0..1) {
                    if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                    if (col < pair.size) r.addView(buildCommCard(pair[col], upvoted, portrait))
                    else r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
                }
                holder.addView(r)
            }
        }
        addGroup("Mobile", mobileItems, portrait = true)
        addGroup("Desktop", desktopItems, portrait = false)
    }

    private fun buildCommCard(item: CommunityWallpaper, upvoted: Set<String>, portrait: Boolean): View {
        val thumbH = if (portrait) dp(250) else dp(112)
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            attachPressScale(this)
            setOnClickListener { showCommunityPreviewDialog(item) }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 8, BORDER)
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
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(0, dp(7), 0, 0)
        })
        card.addView(TextView(this).apply {
            text = "@${item.author}" + if (res.isNotEmpty()) " · $res" else ""
            setTextColor(MUTED)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        })
        val votes = item.upvotes + if (upvoted.contains(item.id)) 1 else 0
        val dlDone = isDownloaded(item)
        val dlBusy = downloadingIds.contains(item.id)
        val act = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(8), 0, 0)
            val isUp = upvoted.contains(item.id)
            addView(TextView(this@MainActivity).apply {
                text = "▲ $votes"
                textSize = 11f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(if (isUp) WHITE else Color.parseColor("#b4b7ba"))
                background = rounded(if (isUp) PILL else Color.TRANSPARENT, 6, if (isUp) FG else BORDER)
                setPadding(dp(9), dp(6), dp(9), dp(6))
                attachPressScale(this)
                setOnClickListener { toggleUpvote(item.id) }
            })
            addView(View(this@MainActivity).apply { layoutParams = LinearLayout.LayoutParams(dp(6), 1) })
            val dlLabel = when {
                dlBusy -> "Saving…"
                dlDone -> "Downloaded"
                else -> "Download"
            }
            addView(secondaryButton(dlLabel, 1f, heightDp = 29, textSizeSp = 11f, enabled = !dlDone && !dlBusy) {
                downloadItem(item)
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
        val maxH = (dm.heightPixels * 0.56f).toInt()
        var pw = maxW
        var ph = (maxW * ih / iw)
        if (ph > maxH) {
            ph = maxH
            pw = (maxH * iw / ih)
        }

        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 10, BORDER)
            setPadding(dp(16), dp(16), dp(16), dp(16))
        }
        val frame = FrameLayout(this).apply {
            background = rounded(BG, 8, BORDER)
            clipToOutline = true
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.FIT_CENTER
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
        }
        frame.addView(img)
        item.thumbUrl?.let { fetchBitmap(it, img) }

        val localFile = File(File(filesDir, "community"), item.mediaFilename)
        var videoView: VideoView? = null
        var fallbackStarted = false
        var animRunning = true
        var animIdx = 0
        val spriteFrames = mutableListOf<Bitmap>()
        val step = object : Runnable {
            override fun run() {
                if (!animRunning || spriteFrames.isEmpty()) return
                img.setImageBitmap(spriteFrames[animIdx % spriteFrames.size])
                animIdx++
                // Calm 650ms cadence only used as offline/codec fallback
                ui.postDelayed(this, 650L)
            }
        }

        fun startSpriteFallback() {
            if (fallbackStarted || !animRunning) return
            fallbackStarted = true
            val url = item.previewUrl ?: return
            val count = if (item.previewFrames > 0) item.previewFrames else 12
            io.execute {
                val bmp = downloadBitmap(url) ?: return@execute
                val fw = bmp.width / count
                if (fw <= 0 || bmp.height <= 0) return@execute
                val list = (0 until count).map { i -> Bitmap.createBitmap(bmp, i * fw, 0, fw, bmp.height) }
                ui.post {
                    if (!animRunning) return@post
                    spriteFrames.addAll(list)
                    ui.post(step)
                }
            }
        }

        if (item.kind == "video") {
            val streamUri = if (localFile.isFile) Uri.fromFile(localFile)
            else item.mediaUrl?.let { Uri.parse(it) }
            if (streamUri != null) {
                val loader = LogoLoaderView(this, dp(36), true).apply {
                    layoutParams = FrameLayout.LayoutParams(dp(36), dp(36), Gravity.CENTER)
                }
                loader.start()
                val v = VideoView(this).apply {
                    layoutParams = FrameLayout.LayoutParams(MATCH, MATCH, Gravity.CENTER)
                    alpha = 0f
                    setVideoURI(streamUri)
                    setOnPreparedListener { mp ->
                        if (!animRunning) return@setOnPreparedListener
                        mp.isLooping = true
                        mp.setVolume(0f, 0f)
                        loader.stop()
                        loader.visibility = View.GONE
                        start()
                        animate().alpha(1f).setDuration(180L).start()
                    }
                    setOnErrorListener { _, _, _ ->
                        loader.stop()
                        loader.visibility = View.GONE
                        visibility = View.GONE
                        startSpriteFallback()
                        true
                    }
                }
                videoView = v
                frame.addView(v)
                frame.addView(loader)
            } else {
                startSpriteFallback()
            }
        }

        dlg.setOnDismissListener {
            animRunning = false
            ui.removeCallbacks(step)
            try { videoView?.stopPlayback() } catch (_: Exception) {}
        }

        box.addView(frame, LinearLayout.LayoutParams(pw, ph).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(12)
        })

        val res = item.resLabel()
        box.addView(TextView(this).apply {
            text = item.title
            setTextColor(FG)
            textSize = 15f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        })
        box.addView(TextView(this).apply {
            text = "@${item.author} · ${item.kind.replaceFirstChar { it.uppercase() }}" + if (res.isNotEmpty()) " · $res" else ""
            setTextColor(MUTED)
            textSize = 12f
            setPadding(0, dp(2), 0, dp(12))
        })

        // Single primary action depending on downloaded state
        if (localFile.isFile) {
            val isApplied = isPurrallaxActive() && prefs.getString("applied_uri", null) == Uri.fromFile(localFile).toString()
            box.addView(primaryButton(if (isApplied) "Applied" else "Apply", 0f, enabled = !isApplied) {
                selectedFile = localFile
                dlg.dismiss()
                applyWallpaperUri(Uri.fromFile(localFile).toString())
            })
        } else {
            val dlBusy = downloadingIds.contains(item.id)
            box.addView(primaryButton(if (dlBusy) "Downloading…" else "Download", 0f, enabled = !dlBusy) {
                downloadItem(item)
                dlg.dismiss()
            })
        }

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
        if (isDownloaded(item) || !downloadingIds.add(item.id)) return
        if (currentTab == "community") applyCommunityView()
        io.execute {
            try {
                val f = community.download(item, File(filesDir, "community"))
                ui.post {
                    downloadingIds.remove(item.id)
                    if (selectedFile == null) selectedFile = f
                    if (currentTab == "community") applyCommunityView()
                    Toast.makeText(this, "Saved ${item.title} to Library", Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                ui.post {
                    downloadingIds.remove(item.id)
                    if (currentTab == "community") applyCommunityView()
                    Toast.makeText(this, "Download failed: ${e.message}", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    private fun fetchBitmap(url: String, img: ImageView) {
        thumbCache[url]?.let { img.setImageBitmap(it); return }
        io.execute {
            val bmp = downloadBitmap(url)
            if (bmp != null) {
                thumbCache[url] = bmp
                ui.post {
                    img.setImageBitmap(bmp)
                    refreshBlurs()
                }
            }
        }
    }

    private fun downloadBitmap(url: String): Bitmap? {
        val key = MessageDigest.getInstance("SHA-256").digest(url.toByteArray())
            .joinToString("") { "%02x".format(it) }.take(16)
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
        content.addView(sectionLabel("Status"))
        val statusCard = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 8, BORDER)
            setPadding(dp(14), dp(12), dp(14), dp(12))
            val active = isPurrallaxActive()
            addView(LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
                addView(TextView(this@MainActivity).apply {
                    text = "Live wallpaper service"
                    setTextColor(FG)
                    textSize = 13f
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                })
                addView(TextView(this@MainActivity).apply {
                    text = if (active) "Active" else "Not set as active live wallpaper"
                    setTextColor(MUTED)
                    textSize = 12f
                })
            })
            addView(View(this@MainActivity).apply {
                background = rounded(if (active) WHITE else BORDER_STRONG, 99)
                layoutParams = LinearLayout.LayoutParams(dp(8), dp(8))
            })
        }
        content.addView(statusCard)

        content.addView(sectionLabel("Playback"))
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 8, BORDER)
        }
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
        content.addView(secondaryButton("Clear thumbnail cache", 0f) {
            cacheDir.listFiles()?.forEach { it.delete() }
            thumbCache.clear()
            Toast.makeText(this, "Cache cleared", Toast.LENGTH_SHORT).show()
        })
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK_VIDEO && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            try {
                contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            } catch (_: SecurityException) {}
            applyWallpaperUri(uri.toString())
        } else if (requestCode == REQ_SET_WALLPAPER) {
            awaitingPickerResult = false
            syncAppliedStatus(showToast = true)
        }
    }

    override fun onDestroy() {
        stopHeroVideo()
        io.shutdownNow()
        super.onDestroy()
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachPressScale(v: View) {
        v.setOnTouchListener { view, ev ->
            when (ev.action) {
                MotionEvent.ACTION_DOWN -> view.animate().scaleX(0.98f).scaleY(0.98f).setDuration(90L).start()
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> view.animate().scaleX(1f).scaleY(1f).setDuration(120L).start()
            }
            false
        }
    }

    private fun segmented(opts: List<Pair<String, String>>, active: String, onPick: (String) -> Unit): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            background = rounded(BG, 6, BORDER)
            setPadding(dp(2), dp(2), dp(2), dp(2))
        }
        var cur = active
        val views = mutableListOf<Pair<String, TextView>>()
        for ((label, value) in opts) {
            val tv = TextView(this).apply {
                text = label
                textSize = 11f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                gravity = Gravity.CENTER
                setPadding(dp(8), dp(6), dp(8), dp(6))
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
                attachPressScale(this)
                setOnClickListener {
                    cur = value
                    for ((v, t) in views) {
                        t.setTextColor(if (v == cur) WHITE else MUTED)
                        t.background = if (v == cur) rounded(PILL, 4) else null
                    }
                    onPick(value)
                }
            }
            views.add(value to tv)
            tv.setTextColor(if (value == cur) WHITE else MUTED)
            tv.background = if (value == cur) rounded(PILL, 4) else null
            bar.addView(tv)
        }
        return bar
    }

    private fun primaryButton(
        label: String,
        weight: Float,
        enabled: Boolean = true,
        onClick: () -> Unit,
    ) = TextView(this).apply {
        text = label
        textSize = 13f
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(if (enabled) DARK_TEXT else MUTED)
        background = rounded(if (enabled) WHITE else CARD, 6, if (enabled) null else BORDER)
        alpha = if (enabled) 1f else 0.78f
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(38), weight)
        else LinearLayout.LayoutParams(MATCH, dp(38))
        isEnabled = enabled
        if (enabled) {
            attachPressScale(this)
            setOnClickListener { onClick() }
        }
    }

    private fun secondaryButton(
        label: String,
        weight: Float,
        heightDp: Int = 38,
        textSizeSp: Float = 12f,
        enabled: Boolean = true,
        onClick: () -> Unit,
    ) = TextView(this).apply {
        text = label
        textSize = textSizeSp
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(if (enabled) FG else MUTED)
        background = rounded(if (enabled) CARD else BG, 6, if (enabled) BORDER_STRONG else BORDER)
        alpha = if (enabled) 1f else 0.72f
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(heightDp), weight)
        else LinearLayout.LayoutParams(MATCH, dp(heightDp))
        isEnabled = enabled
        if (enabled) {
            attachPressScale(this)
            setOnClickListener { onClick() }
        }
    }

    private fun addButton(label: String, onClick: () -> Unit) = TextView(this).apply {
        text = label
        textSize = 12f
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(Color.parseColor("#c4c7c9"))
        background = rounded(Color.TRANSPARENT, 6, BORDER_STRONG)
        setPadding(dp(12), dp(7), dp(12), dp(7))
        attachPressScale(this)
        setOnClickListener { onClick() }
    }

    private fun dangerButton(label: String, onClick: () -> Unit) = TextView(this).apply {
        text = label
        textSize = 12f
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(MUTED)
        background = rounded(Color.TRANSPARENT, 6, BORDER_STRONG)
        setPadding(dp(14), 0, dp(14), 0)
        layoutParams = LinearLayout.LayoutParams(WRAP, dp(38))
        attachPressScale(this)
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
            val sw = StudioToggle(this@MainActivity, prefs.getBoolean(key, defaultVal)) { checked ->
                prefs.edit().putBoolean(key, checked).apply()
            }
            addView(sw, LinearLayout.LayoutParams(dp(40), dp(22)))
        }

    private fun divider() = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, 1)
        setBackgroundColor(BORDER)
    }

    private fun sectionLabel(text: String) = TextView(this).apply {
        this.text = text
        setTextColor(MUTED)
        textSize = 12f
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setPadding(0, dp(14), 0, dp(8))
    }

    private fun rounded(fill: Int, radiusDp: Int, stroke: Int? = null) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = dp(radiusDp).toFloat()
        if (stroke != null) setStroke(1, stroke)
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    /** Flat charcoal/white toggle matching Linux Studio styling (no stock Material switch chrome). */
    private class StudioToggle(
        context: Context,
        initial: Boolean,
        private val onChanged: (Boolean) -> Unit,
    ) : View(context) {
        private var checked = initial
        private var pos = if (initial) 1f else 0f
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val rect = RectF()
        private var anim: ValueAnimator? = null

        init {
            setOnClickListener {
                checked = !checked
                anim?.cancel()
                anim = ValueAnimator.ofFloat(pos, if (checked) 1f else 0f).apply {
                    duration = 140L
                    addUpdateListener {
                        pos = it.animatedValue as Float
                        invalidate()
                    }
                    start()
                }
                onChanged(checked)
            }
        }

        override fun onDraw(canvas: Canvas) {
            val w = width.toFloat()
            val h = height.toFloat()
            val r = h / 2f
            val trackOff = Color.parseColor("#131315")
            val trackOn = Color.parseColor("#e5e1e4")
            paint.style = Paint.Style.FILL
            paint.color = blendColor(trackOff, trackOn, pos)
            rect.set(0.5f, 0.5f, w - 0.5f, h - 0.5f)
            canvas.drawRoundRect(rect, r, r, paint)

            if (pos < 0.99f) {
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = resources.displayMetrics.density
                paint.color = blendColor(BORDER_STRONG, trackOn, pos)
                canvas.drawRoundRect(rect, r, r, paint)
            }

            val pad = h * 0.16f
            val tr = r - pad
            val cx = r + (w - 2f * r) * pos
            paint.style = Paint.Style.FILL
            paint.color = blendColor(MUTED, BG, pos)
            canvas.drawCircle(cx, h / 2f, tr, paint)
        }

        private fun blendColor(c1: Int, c2: Int, t: Float): Int {
            val a = (Color.alpha(c1) + (Color.alpha(c2) - Color.alpha(c1)) * t).toInt()
            val r = (Color.red(c1) + (Color.red(c2) - Color.red(c1)) * t).toInt()
            val g = (Color.green(c1) + (Color.green(c2) - Color.green(c1)) * t).toInt()
            val b = (Color.blue(c1) + (Color.blue(c2) - Color.blue(c1)) * t).toInt()
            return Color.argb(a, r, g, b)
        }
    }

    /** Crisp 24x24 vector icons matching Linux Studio sidebar ICONS. */
    private class NavIconView(context: Context, private val kind: String) : View(context) {
        private var active = false
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeCap = Paint.Cap.ROUND
            strokeJoin = Paint.Join.ROUND
        }

        fun setActive(a: Boolean) {
            if (active != a) {
                active = a
                invalidate()
            }
        }

        override fun onDraw(canvas: Canvas) {
            val s = minOf(width, height) / 24f
            canvas.save()
            canvas.scale(s, s)
            paint.strokeWidth = 1.8f
            paint.color = if (active) WHITE else MUTED
            when (kind) {
                "library" -> {
                    canvas.drawRoundRect(3f, 3f, 21f, 21f, 2f, 2f, paint)
                    canvas.drawCircle(8.5f, 8.5f, 1.5f, paint)
                    val p = Path().apply {
                        moveTo(21f, 15f)
                        lineTo(16f, 10f)
                        lineTo(5f, 21f)
                    }
                    canvas.drawPath(p, paint)
                }
                "community" -> {
                    canvas.drawCircle(12f, 12f, 9.5f, paint)
                    canvas.drawLine(2.5f, 12f, 21.5f, 12f, paint)
                    canvas.drawOval(8f, 2.5f, 16f, 21.5f, paint)
                }
                "settings" -> {
                    canvas.drawCircle(12f, 12f, 3f, paint)
                    canvas.drawCircle(12f, 12f, 7.5f, paint)
                    for (deg in 0 until 360 step 45) {
                        val rad = Math.toRadians(deg.toDouble())
                        val x1 = (12.0 + Math.cos(rad) * 7.5).toFloat()
                        val y1 = (12.0 + Math.sin(rad) * 7.5).toFloat()
                        val x2 = (12.0 + Math.cos(rad) * 10.2).toFloat()
                        val y2 = (12.0 + Math.sin(rad) * 10.2).toFloat()
                        canvas.drawLine(x1, y1, x2, y2, paint)
                    }
                }
            }
            canvas.restore()
        }
    }

    /**
     * Real-content frosted glass backdrop sampling a sibling `source` view at 1/6 scale.
     * Uses GPU `RenderEffect.createBlurEffect` on Android 12+ (API 31+) and bilinear
     * downsampled box blur fallback on Android 9-11. Zero recursion since `source` is a sibling.
     */
    private class FrostedBlurView(
        context: Context,
        private val source: View,
        private val tintColor: Int,
    ) : View(context) {
        private var cacheBmp: Bitmap? = null
        private var cacheCanvas: Canvas? = null
        private val srcLoc = IntArray(2)
        private val myLoc = IntArray(2)
        private val dstRect = RectF()
        private val bmpPaint = Paint(Paint.FILTER_BITMAP_FLAG)
        private var drawing = false
        private val scale = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) 0.16f else 0.08f

        init {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                setRenderEffect(RenderEffect.createBlurEffect(10f, 10f, Shader.TileMode.CLAMP))
            }
        }

        fun refresh() {
            if (alpha > 0.01f && width > 0 && height > 0) {
                invalidate()
            }
        }

        override fun onDraw(canvas: Canvas) {
            if (drawing || width <= 0 || height <= 0) return
            if (source.width <= 0 || source.height <= 0) {
                canvas.drawColor(tintColor)
                return
            }
            val bw = (width * scale).toInt().coerceAtLeast(8)
            val bh = (height * scale).toInt().coerceAtLeast(8)
            if (cacheBmp == null || cacheBmp?.width != bw || cacheBmp?.height != bh) {
                cacheBmp?.recycle()
                cacheBmp = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888)
                cacheCanvas = Canvas(cacheBmp!!)
            }
            val bmp = cacheBmp ?: return
            val c = cacheCanvas ?: return

            drawing = true
            try {
                source.getLocationInWindow(srcLoc)
                getLocationInWindow(myLoc)
                val dx = (srcLoc[0] - myLoc[0]).toFloat()
                val dy = (srcLoc[1] - myLoc[1]).toFloat()
                c.save()
                c.drawColor(BG)
                c.scale(scale, scale)
                c.translate(dx, dy)
                source.draw(c)
                c.restore()
            } catch (_: Throwable) {
                c.drawColor(BG)
            } finally {
                drawing = false
            }

            dstRect.set(0f, 0f, width.toFloat(), height.toFloat())
            canvas.drawBitmap(bmp, null, dstRect, bmpPaint)
            canvas.drawColor(tintColor)
        }

        override fun onDetachedFromWindow() {
            cacheBmp?.recycle()
            cacheBmp = null
            cacheCanvas = null
            super.onDetachedFromWindow()
        }
    }

    companion object {
        private const val MATCH = ViewGroup.LayoutParams.MATCH_PARENT
        private const val WRAP = ViewGroup.LayoutParams.WRAP_CONTENT
        private const val REQ_PICK_VIDEO = 1001
        private const val REQ_SET_WALLPAPER = 1002
        private val BG = Color.parseColor("#131315")
        private val SURFACE = Color.parseColor("#1b1b1d")
        private val CARD = Color.parseColor("#201f21")
        private val PILL = Color.parseColor("#2a2a2c")
        private val BORDER = Color.parseColor("#2a2a2c")
        private val BORDER_STRONG = Color.parseColor("#353437")
        private val FG = Color.parseColor("#e5e1e4")
        private val WHITE = Color.parseColor("#ffffff")
        private val DARK_TEXT = Color.parseColor("#2f3132")
        private val MUTED = Color.parseColor("#8e9193")
    }
}
