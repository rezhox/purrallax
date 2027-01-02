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
import android.graphics.SurfaceTexture
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.media.MediaMetadataRetriever
import android.media.MediaPlayer
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.OpenableColumns
import android.text.Editable
import android.text.TextUtils
import android.text.TextWatcher
import android.util.LruCache
import android.view.Gravity
import android.view.MotionEvent
import android.view.Surface
import android.view.TextureView
import android.view.VelocityTracker
import android.view.View
import android.view.ViewGroup
import android.view.ViewOutlineProvider
import android.view.Window
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import android.view.animation.PathInterpolator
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

/**
 * Native Android UI for Purrallax — clean dark editorial surfaces inspired by
 * macOS/iOS liquid glass and Purrallax Desktop Studio (zero Compose/WebView).
 */
class MainActivity : Activity() {
    private val io = Executors.newFixedThreadPool(3)
    private val ui = Handler(Looper.getMainLooper())
    private val prefs by lazy { getSharedPreferences("purrallax", MODE_PRIVATE) }
    private val community by lazy { CommunityClient() }
    private val taste by lazy { TasteEngine(this) }
    // Bounded LRU thumbnail cache (max 4 MB) instead of unbounded Map
    private val thumbCache = object : LruCache<String, Bitmap>(4 * 1024) {
        override fun sizeOf(key: String, value: Bitmap): Int = (value.allocationByteCount / 1024).coerceAtLeast(1)
    }
    private val aspectCache = mutableMapOf<String, Pair<Int, Int>>()

    private lateinit var content: LinearLayout
    private lateinit var scroll: ScrollView
    private lateinit var headerContainer: FrameLayout
    private lateinit var headerBlur: FrostedBlurView
    private lateinit var headerDivider: View
    private lateinit var headerTitle: TextView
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
    private var prevAppliedUri: String? = null
    private var wasActiveBeforePicker = false
    private var awaitingPickerResult = false

    private var commPage = 1
    private var commFetching = false
    private var commHasMore = true
    private var commQuery = ""
    private var commSearchJob: Runnable? = null
    private var commRaw: MutableList<CommunityWallpaper> = mutableListOf()
    private var commGridHolder: LinearLayout? = null
    private var commStatus: TextView? = null
    private var commLoader: LogoLoaderView? = null
    private var commBottomSpin: LogoLoaderView? = null
    private val downloadingIds = mutableSetOf<String>()
    private val dlProgressMap = mutableMapOf<String, String>()
    private val dlCardButtons = mutableMapOf<String, TextView>()
    private var activePreviewId: String? = null
    private var activePreviewDlBtn: TextView? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val overlay = FrameLayout(this).apply { setBackgroundColor(BG) }
        val root = FrameLayout(this).apply { setBackgroundColor(BG) }

        // Full-bleed scrollable layer sits underneath BOTH frosted header & floating pill navbar
        scroll = ScrollView(this).apply {
            isFillViewport = true
            isVerticalScrollBarEnabled = false
            clipToPadding = false
            // Disable Android 12+ GPU EdgeEffect stretch (desyncs RenderEffect blur); use real translationY spring instead
            overScrollMode = View.OVER_SCROLL_NEVER
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(80), dp(18), dp(112))
        }
        scroll.addView(content)
        root.addView(scroll, FrameLayout.LayoutParams(MATCH, MATCH))

        // Top editorial header with crisp dynamic frosted blur on scroll
        headerContainer = FrameLayout(this)
        headerBlur = FrostedBlurView(this, scroll, Color.parseColor("#78111114")).apply {
            alpha = 0f
        }
        headerContainer.addView(headerBlur, FrameLayout.LayoutParams(MATCH, MATCH))

        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), dp(12), dp(18), dp(10))

            addView(ImageView(this@MainActivity).apply {
                setImageResource(R.mipmap.ic_launcher)
                clipToOutline = true
                outlineProvider = roundRectProvider(7f)
                layoutParams = LinearLayout.LayoutParams(dp(26), dp(26)).apply { rightMargin = dp(10) }
            })

            headerTitle = TextView(this@MainActivity).apply {
                text = "Library"
                textSize = 21f
                letterSpacing = -0.025f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(WHITE)
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            }
            addView(headerTitle)

            headerAddBtn = TextView(this@MainActivity).apply {
                text = "+ Add"
                textSize = 12.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(FG)
                background = rounded(Color.parseColor("#1FFFFFFF"), 999)
                setPadding(dp(14), dp(7), dp(14), dp(7))
                attachPressScale(this)
                setOnClickListener { openVideoPicker() }
            }
            addView(headerAddBtn)
        }
        headerContainer.addView(header, FrameLayout.LayoutParams(MATCH, WRAP))

        headerDivider = View(this).apply {
            setBackgroundColor(Color.parseColor("#1AFFFFFF"))
            alpha = 0f
        }
        headerContainer.addView(headerDivider, FrameLayout.LayoutParams(MATCH, 1, Gravity.BOTTOM))
        headerContainer.clipChildren = true
        root.addView(headerContainer, FrameLayout.LayoutParams(MATCH, dp(58), Gravity.TOP))

        // Floating elevated liquid-glass pill navbar (live dynamic frosted blur + depth)
        pillWrapper = FrameLayout(this).apply {
            clipToOutline = true
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, view.height / 2f)
                }
            }
            elevation = dp(18).toFloat()
        }
        pillBlur = FrostedBlurView(this, scroll, Color.parseColor("#5C141418"))
        pillWrapper.addView(pillBlur, FrameLayout.LayoutParams(MATCH, MATCH))

        // Crisp translucent glass rim + depth hairline
        pillWrapper.addView(View(this).apply {
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#10FFFFFF"))
                cornerRadius = dp(999).toFloat()
                setStroke(1.coerceAtLeast(dp(1)), Color.parseColor("#2EFFFFFF"))
            }
        }, FrameLayout.LayoutParams(MATCH, MATCH))

        val pillContent = FrameLayout(this).apply {
            setPadding(dp(6), dp(6), dp(6), dp(6))
            clipToOutline = true
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setRoundRect(0, 0, view.width, view.height, view.height / 2f)
                }
            }
        }
        // Subtle dimensional active bubble indicator (strictly inside pill bounds)
        pillBubble = View(this).apply {
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#2CFFFFFF"))
                cornerRadius = dp(999).toFloat()
                setStroke(1, Color.parseColor("#26FFFFFF"))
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
                textSize = 10f
                gravity = Gravity.CENTER
                letterSpacing = 0.01f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(0, dp(2), 0, 0)
            }
            val item = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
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

        val pillLp = FrameLayout.LayoutParams(dp(316), dp(58), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
            bottomMargin = dp(16)
        }
        root.addView(pillWrapper, pillLp)

        // Real-time dynamic frosted blur refresh on scroll, fling, and layout changes
        scroll.setOnScrollChangeListener { v, _, scrollY, _, _ ->
            val p = (scrollY.toFloat() / dp(28)).coerceIn(0f, 1f)
            headerBlur.alpha = p
            headerDivider.alpha = p
            headerBlur.refresh()
            pillBlur.refresh()
            if (currentTab == "community" && !commFetching && commHasMore && commRaw.isNotEmpty() && commQuery.isEmpty()) {
                val ch = (v as? ScrollView)?.getChildAt(0)
                if (ch != null && scrollY + v.height >= ch.height - dp(280)) {
                    fetchCommunityPage(append = true)
                }
            }
        }
        scroll.viewTreeObserver.addOnScrollChangedListener {
            val p = (scroll.scrollY.toFloat() / dp(28)).coerceIn(0f, 1f)
            headerBlur.alpha = p
            headerDivider.alpha = p
            headerBlur.refresh()
            pillBlur.refresh()
        }
        var overDragActive = false
        var overDragStartY = 0f
        scroll.setOnTouchListener { s, ev ->
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    content.animate().cancel()
                    overDragActive = false
                }
                MotionEvent.ACTION_MOVE -> {
                    animateBlurFor(420L)
                    val atTop = !s.canScrollVertically(-1)
                    val atBottom = !s.canScrollVertically(1)
                    if (!overDragActive && (atTop || atBottom)) {
                        overDragActive = true
                        overDragStartY = ev.rawY
                    }
                    if (overDragActive) {
                        val dy = ev.rawY - overDragStartY
                        val pullingTop = atTop && dy > 0f
                        val pullingBottom = atBottom && dy < 0f
                        if (pullingTop || pullingBottom) {
                            val maxPull = dp(90).toFloat()
                            val ty = (dy * 0.30f).coerceIn(-maxPull, maxPull)
                            content.translationY = ty
                            headerBlur.refresh()
                            pillBlur.refresh()
                        } else if (content.translationY != 0f) {
                            content.translationY = 0f
                            overDragActive = false
                        }
                    }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    overDragActive = false
                    if (content.translationY != 0f) {
                        content.animate()
                            .translationY(0f)
                            .setDuration(320L)
                            .setInterpolator(PathInterpolator(0.22f, 1.12f, 0.36f, 1f))
                            .setUpdateListener {
                                headerBlur.refresh()
                                pillBlur.refresh()
                            }
                            .start()
                        animateBlurFor(360L)
                    } else {
                        animateBlurFor(420L)
                    }
                }
            }
            false
        }

        // Android 15+ edge-to-edge safe insets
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
            header.setPadding(dp(18) + leftInsetPx, dp(10) + topInsetPx, dp(18) + rightInsetPx, dp(10))
            val hlp = headerContainer.layoutParams as FrameLayout.LayoutParams
            hlp.height = topInsetPx + dp(58)
            headerContainer.layoutParams = hlp
            content.setPadding(dp(18) + leftInsetPx, topInsetPx + dp(66), dp(18) + rightInsetPx, bottomInsetPx + dp(100))
            val lp = pillWrapper.layoutParams as FrameLayout.LayoutParams
            lp.bottomMargin = dp(14) + bottomInsetPx
            pillWrapper.layoutParams = lp
            refreshBlurs()
            insets
        }

        overlay.addView(root, FrameLayout.LayoutParams(MATCH, MATCH))

        // Sleek centered splash with vsync-locked Purrallax logo animation (~2 wave cycles)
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
                letterSpacing = -0.02f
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
            }, 1050L)
        }
        overlay.addView(splash, FrameLayout.LayoutParams(MATCH, MATCH))

        setContentView(overlay)
        configureSystemBars()
        root.requestApplyInsets()
        syncAppliedStatus(showToast = false)
        switchTab("library")
    }

    private fun isImageFile(file: File): Boolean {
        val n = file.name.lowercase()
        return n.endsWith(".jpg") || n.endsWith(".jpeg") || n.endsWith(".png") || n.endsWith(".webp")
    }

    private fun openVideoPicker() {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "video/*"
        }, REQ_PICK_VIDEO)
    }

    private var blurAnimEndMs = 0L
    private val blurPump = object : Runnable {
        override fun run() {
            headerBlur.refresh()
            pillBlur.refresh()
            if (SystemClock.uptimeMillis() < blurAnimEndMs) {
                pillBlur.postOnAnimation(this)
            }
        }
    }

    private fun animateBlurFor(durationMs: Long) {
        val target = SystemClock.uptimeMillis() + durationMs
        if (target > blurAnimEndMs) blurAnimEndMs = target
        pillBlur.removeCallbacks(blurPump)
        pillBlur.postOnAnimation(blurPump)
    }

    private fun refreshBlurs() {
        animateBlurFor(260L)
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
                pillBubble.scaleX = 1f
                pillBubble.scaleY = 1f
                // Subtle SwiftUI-like damped micro-spring (stays strictly inside pill clip bounds)
                pillBubble.animate()
                    .scaleX(1.035f)
                    .scaleY(0.965f)
                    .setDuration(110L)
                    .setInterpolator(DecelerateInterpolator())
                    .withEndAction {
                        pillBubble.animate()
                            .scaleX(1f)
                            .scaleY(1f)
                            .setDuration(220L)
                            .setInterpolator(PathInterpolator(0.22f, 1.25f, 0.36f, 1f))
                            .start()
                    }
                    .start()
                ValueAnimator.ofFloat(startX, targetX).apply {
                    duration = 280L
                    interpolator = PathInterpolator(0.22f, 1.12f, 0.36f, 1f)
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
        if (!awaitingPickerResult) {
            syncAppliedStatus(showToast = false, resultCode = null)
            // Re-check shortly after return: some OEM skins commit wallpaperInfo asynchronously
            ui.postDelayed({ syncAppliedStatus(showToast = false, resultCode = null) }, 350L)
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

    private var lastKnownActive: Boolean? = null
    private var lastKnownAppliedUri: String? = null

    private fun restorePendingPreviewUri() {
        val restore = prevAppliedUri
        if (!restore.isNullOrBlank()) prefs.edit().putString("video_uri", restore).apply()
        else prefs.edit().remove("video_uri").apply()
    }

    private fun commitPendingWallpaper(pending: String, showToast: Boolean) {
        prefs.edit()
            .putString("applied_uri", pending)
            .putString("video_uri", pending)
            .commit()
        Uri.parse(pending).path?.let { promoteLibraryName(File(it).name) }
        pendingApplyUri = null
        prevAppliedUri = null
        wasActiveBeforePicker = false
        if (showToast) Toast.makeText(this, "Wallpaper applied", Toast.LENGTH_SHORT).show()
    }

    private fun syncAppliedStatus(showToast: Boolean, resultCode: Int? = null) {
        val active = isPurrallaxActive()
        val pending = pendingApplyUri
        var changed = false

        if (!pending.isNullOrBlank()) {
            when (resultCode) {
                RESULT_OK -> {
                    if (active) {
                        commitPendingWallpaper(pending, showToast)
                        changed = true
                    } else {
                        // Some OEMs update wallpaperInfo slightly after returning RESULT_OK
                        ui.postDelayed({
                            if (pendingApplyUri == pending && isPurrallaxActive()) {
                                commitPendingWallpaper(pending, showToast)
                                lastKnownActive = true
                                lastKnownAppliedUri = pending
                                if (currentTab == "library") renderLibrary()
                            } else if (pendingApplyUri == pending) {
                                restorePendingPreviewUri()
                                pendingApplyUri = null
                                prevAppliedUri = null
                                wasActiveBeforePicker = false
                                if (showToast) Toast.makeText(this, "Not applied — live wallpaper was not set", Toast.LENGTH_SHORT).show()
                            }
                        }, 350L)
                    }
                }
                RESULT_CANCELED -> {
                    if (!wasActiveBeforePicker && active) {
                        // Fresh activation: some OEM pickers return RESULT_CANCELED even on Set
                        commitPendingWallpaper(pending, showToast)
                        changed = true
                    } else {
                        // User pressed Back / Cancel (or already had Purrallax active): DO NOT apply!
                        restorePendingPreviewUri()
                        pendingApplyUri = null
                        prevAppliedUri = null
                        wasActiveBeforePicker = false
                        if (showToast) Toast.makeText(this, "Cancelled — kept current wallpaper", Toast.LENGTH_SHORT).show()
                        changed = true
                    }
                }
                null -> {
                    // Background/onResume check without a picker resultCode:
                    // only commit if this was a fresh activation and OS now reports Purrallax active.
                    if (!wasActiveBeforePicker && active) {
                        commitPendingWallpaper(pending, showToast)
                        changed = true
                    } else if (!active) {
                        restorePendingPreviewUri()
                        pendingApplyUri = null
                        prevAppliedUri = null
                        wasActiveBeforePicker = false
                    }
                }
            }
        } else if (!active && !prefs.getString("applied_uri", null).isNullOrBlank()) {
            prefs.edit().remove("applied_uri").apply()
            changed = true
        }

        val curApplied = prefs.getString("applied_uri", null)
        if (lastKnownActive != active || lastKnownAppliedUri != curApplied) {
            lastKnownActive = active
            lastKnownAppliedUri = curApplied
            changed = true
        }
        if (changed) {
            when (currentTab) {
                "library" -> renderLibrary()
                "settings" -> {
                    content.removeAllViews()
                    renderSettings()
                }
            }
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
        headerTitle.text = when (tab) {
            "library" -> "Library"
            "community" -> "Community"
            else -> "Settings"
        }
        when (tab) {
            "library" -> {
                headerAddBtn.text = "+ Add"
                headerAddBtn.visibility = View.VISIBLE
            }
            else -> headerAddBtn.visibility = View.GONE
        }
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
        content.alpha = 0f
        content.translationY = dp(10).toFloat()
        when (tab) {
            "library" -> renderLibrary()
            "community" -> renderCommunity()
            "settings" -> renderSettings()
        }
        content.animate()
            .alpha(1f)
            .translationY(0f)
            .setDuration(220L)
            .setInterpolator(PathInterpolator(0.22f, 1f, 0.36f, 1f))
            .start()
        refreshBlurs()
    }

    private fun loadLibraryOrder(): List<String> {
        val raw = prefs.getString("library_order", "") ?: ""
        return raw.split('\n').map { it.trim() }.filter { it.isNotEmpty() }
    }

    private fun promoteLibraryName(name: String) {
        if (name.isBlank()) return
        val next = mutableListOf(name)
        loadLibraryOrder().forEach { if (it != name && !next.contains(it)) next.add(it) }
        prefs.edit().putString("library_order", next.joinToString("\n")).apply()
    }

    private fun libraryFiles(): List<File> {
        val dir = File(filesDir, "community")
        val raw = dir.listFiles()?.filter { it.isFile }.orEmpty()
        val order = loadLibraryOrder().withIndex().associate { it.value to it.index }
        return raw.sortedWith(
            compareBy<File>({ order[it.name] ?: Int.MAX_VALUE }, { -it.lastModified() }),
        )
    }

    private fun renderLibrary() {
        stopHeroVideo()
        content.removeAllViews()
        val files = libraryFiles()

        if (files.isEmpty()) {
            selectedFile = null
            val empty = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
                setPadding(dp(28), dp(24), dp(28), dp(64))

                val mark = LogoLoaderView(this@MainActivity, dp(52), false).apply { alpha = 0.42f }
                addView(mark, LinearLayout.LayoutParams(dp(52), dp(52)))

                addView(TextView(this@MainActivity).apply {
                    text = "Your library is empty"
                    textSize = 17f
                    letterSpacing = -0.015f
                    gravity = Gravity.CENTER
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                    setTextColor(WHITE)
                    setPadding(0, dp(14), 0, 0)
                }, LinearLayout.LayoutParams(WRAP, WRAP))

                addView(TextView(this@MainActivity).apply {
                    text = "Download wallpapers from Community\nor add a video from your device."
                    textSize = 13f
                    lineSpacingExtra(dp(3).toFloat())
                    gravity = Gravity.CENTER
                    setTextColor(MUTED)
                    setPadding(0, dp(6), 0, dp(22))
                }, LinearLayout.LayoutParams(WRAP, WRAP))

                addView(primaryPillButton("Browse Community", heightDp = 42, horizontalPadDp = 24) {
                    switchTab("community")
                }, LinearLayout.LayoutParams(WRAP, dp(42)))
            }
            content.addView(empty)
            return
        }

        val portraitFiles = files.filter { isPortraitFile(it) }
        val landscapeFiles = files.filter { !isPortraitFile(it) }
        if (landscapeFiles.isNotEmpty() && portraitFiles.isNotEmpty()) {
            content.addView(sectionLabel("MOBILE"))
            addLocalGrid(portraitFiles, portrait = true)
            content.addView(sectionLabel("DESKTOP"))
            addLocalGrid(landscapeFiles, portrait = false)
        } else if (portraitFiles.isNotEmpty()) {
            addLocalGrid(portraitFiles, portrait = true)
        } else {
            addLocalGrid(landscapeFiles, portrait = false)
        }
    }

    private fun createBottomSheetDialog(): Dialog {
        return Dialog(this, android.R.style.Theme_Translucent_NoTitleBar).apply {
            requestWindowFeature(Window.FEATURE_NO_TITLE)
            window?.apply {
                setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
                setLayout(MATCH, MATCH)
                @Suppress("DEPRECATION")
                navigationBarColor = Color.TRANSPARENT
                @Suppress("DEPRECATION")
                statusBarColor = Color.TRANSPARENT
                clearFlags(WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS)
                addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS)
                addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND)
                setDimAmount(0.68f)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    setDecorFitsSystemWindows(false)
                }
            }
        }
    }

    private fun presentBottomSheet(dlg: Dialog, sheet: View) {
        val wrapper = FrameLayout(this).apply {
            setBackgroundColor(Color.TRANSPARENT)
            setOnClickListener { dlg.dismiss() }
        }
        sheet.isClickable = true
        wrapper.addView(sheet, FrameLayout.LayoutParams(MATCH, WRAP, Gravity.BOTTOM))
        dlg.setContentView(wrapper, ViewGroup.LayoutParams(MATCH, MATCH))
        dlg.window?.setLayout(MATCH, MATCH)
        attachBottomSheetDrag(dlg, sheet)
        dlg.show()
    }

    private fun attachTextureVideo(
        frame: FrameLayout,
        primaryUri: Uri,
        fallbackUri: Uri?,
        loader: LogoLoaderView?,
        onDismissHook: (() -> Unit) -> Unit,
    ) {
        var player: MediaPlayer? = null
        var activeSurface: Surface? = null
        var triedFb = false
        var released = false

        fun releasePlayer() {
            released = true
            try { player?.stop() } catch (_: Exception) {}
            try { player?.release() } catch (_: Exception) {}
            player = null
            try { activeSurface?.release() } catch (_: Exception) {}
            activeSurface = null
        }

        val tv = TextureView(this).apply {
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
            alpha = 0f
        }
        var lastVidW = 0
        var lastVidH = 0
        fun applyPreviewCenterCrop(viewW: Int, viewH: Int) {
            if (lastVidW <= 0 || lastVidH <= 0 || viewW <= 0 || viewH <= 0) return
            val srcRatio = lastVidW.toFloat() / lastVidH.toFloat()
            val dstRatio = viewW.toFloat() / viewH.toFloat()
            val sx: Float
            val sy: Float
            if (srcRatio > dstRatio) {
                sx = srcRatio / dstRatio
                sy = 1f
            } else {
                sx = 1f
                sy = dstRatio / srcRatio
            }
            val m = android.graphics.Matrix()
            m.setScale(sx, sy, viewW / 2f, viewH / 2f)
            tv.setTransform(m)
        }
        tv.addOnLayoutChangeListener { _, l, t, r, b, _, _, _, _ ->
            applyPreviewCenterCrop(r - l, b - t)
        }
        fun startWith(uri: Uri, st: SurfaceTexture) {
            if (released) return
            try {
                player?.release()
            } catch (_: Exception) {}
            try {
                val surf = Surface(st)
                activeSurface?.release()
                activeSurface = surf
                val mp = MediaPlayer().apply {
                    isLooping = true
                    setVolume(0f, 0f)
                    setSurface(surf)
                    setDataSource(this@MainActivity, uri)
                    setOnVideoSizeChangedListener { _, vw, vh ->
                        if (!released && vw > 0 && vh > 0) {
                            lastVidW = vw
                            lastVidH = vh
                            applyPreviewCenterCrop(tv.width, tv.height)
                        }
                    }
                    setOnInfoListener { _, what, _ ->
                        if (what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START && !released) {
                            loader?.stop()
                            loader?.visibility = View.GONE
                            tv.animate().alpha(1f).setDuration(180L).start()
                        }
                        false
                    }
                    setOnPreparedListener {
                        if (released) { release(); return@setOnPreparedListener }
                        start()
                        // Safety fade if device driver doesn't emit MEDIA_INFO_VIDEO_RENDERING_START
                        ui.postDelayed({
                            if (!released && tv.alpha < 0.5f) {
                                loader?.stop()
                                loader?.visibility = View.GONE
                                tv.animate().alpha(1f).setDuration(180L).start()
                            }
                        }, 300L)
                    }
                    setOnErrorListener { _, _, _ ->
                        if (!triedFb && fallbackUri != null && !released) {
                            triedFb = true
                            startWith(fallbackUri, st)
                        } else {
                            loader?.stop()
                            loader?.visibility = View.GONE
                            tv.visibility = View.GONE
                        }
                        true
                    }
                    prepareAsync()
                }
                player = mp
            } catch (_: Exception) {
                if (!triedFb && fallbackUri != null && !released) {
                    triedFb = true
                    startWith(fallbackUri, st)
                } else {
                    loader?.stop()
                    loader?.visibility = View.GONE
                }
            }
        }
        tv.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(st: SurfaceTexture, w: Int, h: Int) {
                startWith(primaryUri, st)
            }
            override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, w: Int, h: Int) {}
            override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
                releasePlayer()
                return true
            }
            override fun onSurfaceTextureUpdated(st: SurfaceTexture) {
                if (!released && tv.alpha < 0.5f) {
                    loader?.stop()
                    loader?.visibility = View.GONE
                    tv.alpha = 1f
                }
            }
        }
        frame.addView(tv)
        onDismissHook { releasePlayer() }
    }

    private fun showLocalPreviewSheet(file: File) {
        val dlg = createBottomSheetDialog()

        val (vw, vh) = if (isImageFile(file)) {
            val b = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(file.absolutePath, b)
            b.outWidth.coerceAtLeast(1) to b.outHeight.coerceAtLeast(1)
        } else getVideoDimensions(file)
        val dm = resources.displayMetrics
        val maxW = (dm.widthPixels * 0.86f).toInt()
        val maxH = (dm.heightPixels * 0.56f).toInt()
        var pw = maxW
        var ph = (maxW * vh / vw.coerceAtLeast(1))
        if (ph > maxH) {
            ph = maxH
            pw = (maxH * vw / vh.coerceAtLeast(1))
        }

        val sheet = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#18181B"))
                cornerRadii = floatArrayOf(
                    dp(24).toFloat(), dp(24).toFloat(),
                    dp(24).toFloat(), dp(24).toFloat(),
                    0f, 0f, 0f, 0f,
                )
            }
            setPadding(dp(18), dp(10), dp(18), dp(18) + bottomInsetPx)
            addView(View(this@MainActivity).apply {
                background = rounded(Color.parseColor("#38FFFFFF"), 999)
                layoutParams = LinearLayout.LayoutParams(dp(36), dp(4)).apply {
                    gravity = Gravity.CENTER_HORIZONTAL
                    bottomMargin = dp(14)
                }
            })
        }

        val frame = FrameLayout(this).apply {
            clipToOutline = true
            outlineProvider = roundRectProvider(14f)
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
        }
        frame.addView(img)
        loadLocalThumb(file, img)

        if (!isImageFile(file)) {
            attachTextureVideo(frame, Uri.fromFile(file), null, null) { cleanup ->
                dlg.setOnDismissListener { cleanup() }
            }
        }

        sheet.addView(frame, LinearLayout.LayoutParams(pw, ph).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(16)
        })

        val fileUri = Uri.fromFile(file).toString()
        val isImg = isImageFile(file)
        val isApplied = if (isImg) {
            prefs.getString("applied_uri", null) == fileUri
        } else {
            isPurrallaxActive() && prefs.getString("applied_uri", null) == fileUri
        }

        sheet.addView(TextView(this).apply {
            text = prettyTitle(file.nameWithoutExtension)
            setTextColor(WHITE)
            textSize = 18f
            letterSpacing = -0.02f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        })
        sheet.addView(TextView(this).apply {
            text = "${vw}×${vh} · ${if (isImg) "Image" else "Video"}" + if (isApplied) " · Active" else ""
            setTextColor(if (isApplied) FG else MUTED)
            textSize = 12.5f
            setPadding(0, dp(3), 0, dp(16))
        })

        sheet.addView(primaryButton(if (isApplied) "Applied" else "Set wallpaper", 0f, heightDp = 46, enabled = !isApplied) {
            selectedFile = file
            dlg.dismiss()
            if (isImg) applyStaticImageFile(file) else applyWallpaperUri(fileUri)
        })
        sheet.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(1, dp(8)) })
        sheet.addView(softButton("Remove from Library", 0f, heightDp = 40, textSizeSp = 12.5f) {
            dlg.dismiss()
            file.delete()
            if (prefs.getString("video_uri", null) == fileUri) prefs.edit().remove("video_uri").apply()
            if (prefs.getString("applied_uri", null) == fileUri) prefs.edit().remove("applied_uri").apply()
            selectedFile = null
            renderLibrary()
            Toast.makeText(this@MainActivity, "Removed", Toast.LENGTH_SHORT).show()
        })

        presentBottomSheet(dlg, sheet)
    }

    private fun prettyTitle(raw: String): String {
        return raw.replace(Regex("[._-][0-9]{3,4}x[0-9]{3,4}$", RegexOption.IGNORE_CASE), "")
            .replace(Regex("-[0-9a-f]{8}$"), "")
            .replace('-', ' ')
            .replace('_', ' ')
            .split(' ')
            .filter { it.isNotBlank() }
            .joinToString(" ") { w -> w.replaceFirstChar { it.uppercase() } }
            .ifBlank { raw }
    }

    private fun addLocalGrid(files: List<File>, portrait: Boolean) {
        val thumbH = if (portrait) dp(248) else dp(112)
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        var cardIdx = 0
        files.chunked(2).forEach { pair ->
            val r = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(16) }
            }
            for (col in 0..1) {
                if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                if (col < pair.size) {
                    val card = buildLocalCard(pair[col], thumbH)
                    revealCard(card, cardIdx++)
                    r.addView(card)
                } else r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
            }
            grid.addView(r)
        }
        content.addView(grid)
    }

    private fun buildLocalCard(file: File, thumbH: Int): View {
        val isApplied = isPurrallaxActive() && prefs.getString("applied_uri", null) == Uri.fromFile(file).toString()
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            attachPressScale(this)
            setOnClickListener {
                selectedFile = file
                showLocalPreviewSheet(file)
            }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 14)
            clipToOutline = true
            outlineProvider = roundRectProvider(14f)
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, thumbH)
        }
        frame.addView(img)
        if (isApplied) {
            frame.addView(TextView(this).apply {
                text = "Active"
                textSize = 10f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(BG)
                background = rounded(WHITE, 999)
                setPadding(dp(8), dp(3), dp(8), dp(3))
                layoutParams = FrameLayout.LayoutParams(WRAP, WRAP, Gravity.TOP or Gravity.START).apply {
                    leftMargin = dp(8)
                    topMargin = dp(8)
                }
            })
        }
        card.addView(frame, LinearLayout.LayoutParams(MATCH, thumbH))
        card.addView(TextView(this).apply {
            text = prettyTitle(file.nameWithoutExtension)
            setTextColor(FG)
            textSize = 13f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(dp(2), dp(7), dp(2), 0)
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
            val w = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH)?.toIntOrNull() ?: 720
            val h = r.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT)?.toIntOrNull() ?: 1280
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
        if (isImageFile(file)) {
            val b = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(file.absolutePath, b)
            return b.outHeight > b.outWidth * 1.05f
        }
        val (w, h) = getVideoDimensions(file)
        return h > w * 1.15f
    }

    private fun applyStaticImageFile(file: File) {
        Toast.makeText(this, "Applying wallpaper…", Toast.LENGTH_SHORT).show()
        io.execute {
            try {
                val raw = BitmapFactory.decodeFile(file.absolutePath)
                    ?: throw IllegalStateException("Could not decode image")
                val dm = resources.displayMetrics
                val targetRatio = dm.widthPixels.toFloat() / dm.heightPixels.toFloat().coerceAtLeast(1f)
                val srcRatio = raw.width.toFloat() / raw.height.toFloat().coerceAtLeast(1f)
                val bmp = if (kotlin.math.abs(srcRatio - targetRatio) > 0.02f) {
                    val cropW: Int
                    val cropH: Int
                    if (srcRatio > targetRatio) {
                        cropH = raw.height
                        cropW = (raw.height * targetRatio).toInt().coerceIn(1, raw.width)
                    } else {
                        cropW = raw.width
                        cropH = (raw.width / targetRatio).toInt().coerceIn(1, raw.height)
                    }
                    val ox = (raw.width - cropW) / 2
                    val oy = (raw.height - cropH) / 2
                    val c = Bitmap.createBitmap(raw, ox, oy, cropW, cropH)
                    if (c !== raw) raw.recycle()
                    c
                } else {
                    raw
                }
                WallpaperManager.getInstance(this).setBitmap(bmp)
                val uri = Uri.fromFile(file).toString()
                promoteLibraryName(file.name)
                prefs.edit().putString("applied_uri", uri).apply()
                taste.record(file.nameWithoutExtension, 4.0)
                ui.post {
                    Toast.makeText(this, "Wallpaper applied", Toast.LENGTH_SHORT).show()
                    if (currentTab == "library") renderLibrary()
                }
            } catch (e: Exception) {
                ui.post { Toast.makeText(this, "Apply failed: ${e.message}", Toast.LENGTH_SHORT).show() }
            }
        }
    }

    private fun thumbMaxDim(): Int = if (prefs.getBoolean("low_memory_mode", false)) 384 else 640

    private fun decodeSampledBytes(bytes: ByteArray, maxDim: Int): Bitmap? {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
        var sample = 1
        while (bounds.outWidth / sample > maxDim * 2 || bounds.outHeight / sample > maxDim * 2) {
            sample *= 2
        }
        val opts = BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = if (prefs.getBoolean("low_memory_mode", false)) Bitmap.Config.RGB_565 else Bitmap.Config.ARGB_8888
        }
        return BitmapFactory.decodeByteArray(bytes, 0, bytes.size, opts)
    }

    private fun decodeSampledFile(path: String, maxDim: Int): Bitmap? {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(path, bounds)
        var sample = 1
        while (bounds.outWidth / sample > maxDim * 2 || bounds.outHeight / sample > maxDim * 2) {
            sample *= 2
        }
        val opts = BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = if (prefs.getBoolean("low_memory_mode", false)) Bitmap.Config.RGB_565 else Bitmap.Config.ARGB_8888
        }
        return BitmapFactory.decodeFile(path, opts)
    }

    private fun loadLocalThumb(file: File, img: ImageView) {
        val maxDim = thumbMaxDim()
        val key = "local:${file.absolutePath}:${file.lastModified()}:$maxDim"
        thumbCache.get(key)?.let { img.setImageBitmap(it); return }
        io.execute {
            val bmp = try {
                if (isImageFile(file)) {
                    decodeSampledFile(file.absolutePath, maxDim)
                } else {
                    val r = MediaMetadataRetriever()
                    r.setDataSource(file.absolutePath)
                    val b = r.getScaledFrameAtTime(0L, MediaMetadataRetriever.OPTION_CLOSEST_SYNC, maxDim, maxDim)
                    r.release()
                    b
                }
            } catch (_: Exception) {
                null
            }
            if (bmp != null) {
                thumbCache.put(key, bmp)
                ui.post {
                    img.setImageBitmap(bmp)
                    refreshBlurs()
                }
            }
        }
    }

    private fun applyWallpaperUri(uri: String) {
        // Always open the system Live Wallpaper Picker so the user can preview & confirm
        // before replacing an already active wallpaper.
        wasActiveBeforePicker = isPurrallaxActive()
        prevAppliedUri = prefs.getString("applied_uri", null)
        pendingApplyUri = uri
        awaitingPickerResult = true
        // Only update video_uri (preview engine reads video_uri; active home engine keeps applied_uri).
        prefs.edit().putString("video_uri", uri).commit()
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
            restorePendingPreviewUri()
            awaitingPickerResult = false
            pendingApplyUri = null
            prevAppliedUri = null
            wasActiveBeforePicker = false
            Toast.makeText(this, "Live wallpaper picker unavailable", Toast.LENGTH_SHORT).show()
        }
    }

    private fun renderCommunity() {
        // MotionBGs mobile portrait MP4 wallpapers only
        // Borderless modern pill search input with evolving For You tag hint
        val topTag = taste.topTag()
        val searchWrap = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 999)
            setPadding(dp(14), dp(0), dp(14), dp(0))
            layoutParams = LinearLayout.LayoutParams(MATCH, dp(42)).apply { bottomMargin = dp(14) }
            addView(SearchIconView(this@MainActivity), LinearLayout.LayoutParams(dp(16), dp(16)).apply { rightMargin = dp(10) })
            addView(EditText(this@MainActivity).apply {
                hint = if (topTag != null) "Search (For You: $topTag)" else "Search mobile wallpapers"
                setHintTextColor(MUTED_DIM)
                setTextColor(WHITE)
                textSize = 13.5f
                setSingleLine(true)
                background = null
                setText(commQuery)
                layoutParams = LinearLayout.LayoutParams(0, MATCH, 1f)
                addTextChangedListener(object : TextWatcher {
                    override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                    override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                    override fun afterTextChanged(s: Editable?) {
                        val nextQ = s?.toString()?.trim().orEmpty()
                        if (nextQ == commQuery) return
                        commQuery = nextQ
                        commSearchJob?.let { ui.removeCallbacks(it) }
                        val job = Runnable {
                            if (commQuery.length >= 2) taste.record(commQuery, 2.5)
                            commPage = 1
                            commHasMore = true
                            commRaw.clear()
                            fetchCommunityPage(append = false)
                        }
                        commSearchJob = job
                        ui.postDelayed(job, 550L)
                    }
                })
            })
        }
        content.addView(searchWrap)

        val loader = LogoLoaderView(this, dp(44), true).apply {
            layoutParams = LinearLayout.LayoutParams(dp(44), dp(44)).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                topMargin = dp(42)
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

        // Centered bottom spinner only for infinite scroll (no "Load More" button)
        val bspin = LogoLoaderView(this, dp(28), true).apply {
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(dp(28), dp(28)).apply {
                gravity = Gravity.CENTER_HORIZONTAL
                topMargin = dp(12)
                bottomMargin = dp(18)
            }
        }
        commBottomSpin = bspin
        content.addView(bspin)

        if (commRaw.isNotEmpty()) {
            loader.visibility = View.GONE
            applyCommunityView()
        } else {
            fetchCommunityPage(append = false)
        }
    }

    private fun fetchCommunityPage(append: Boolean) {
        if (commFetching) return
        commFetching = true
        val reqQuery = commQuery
        val reqPage = if (append) commPage + 1 else 1
        if (append) {
            commBottomSpin?.visibility = View.VISIBLE
            commBottomSpin?.start()
        } else {
            dlCardButtons.clear()
            commGridHolder?.removeAllViews()
            commLoader?.visibility = View.VISIBLE
            commLoader?.start()
            commStatus?.text = "Loading MotionBGs mobile…"
            commStatus?.visibility = View.VISIBLE
        }
        io.execute {
            try {
                val items = community.fetch(reqQuery, reqPage)
                ui.post {
                    commFetching = false
                    if (currentTab != "community" || reqQuery != commQuery) return@post
                    commLoader?.stop()
                    commLoader?.visibility = View.GONE
                    commBottomSpin?.stop()
                    commBottomSpin?.visibility = View.GONE
                    if (!append) {
                        commRaw.clear()
                        commRaw.addAll(taste.rank(items))
                    } else {
                        val existing = commRaw.map { it.id }.toSet()
                        val fresh = items.filter { !existing.contains(it.id) }
                        if (fresh.isEmpty()) commHasMore = false
                        else commRaw.addAll(fresh)
                    }
                    commPage = reqPage
                    if (reqQuery.isNotEmpty() || items.isEmpty()) commHasMore = false
                    applyCommunityView()
                    refreshBlurs()
                }
            } catch (e: Exception) {
                ui.post {
                    commFetching = false
                    if (currentTab != "community") return@post
                    commLoader?.stop()
                    commLoader?.visibility = View.GONE
                    commBottomSpin?.stop()
                    commBottomSpin?.visibility = View.GONE
                    if (!append) {
                        commStatus?.text = "Could not load feed: ${e.message}"
                        commStatus?.visibility = View.VISIBLE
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
        dlCardButtons.clear()
        holder.removeAllViews()
        status.text = when {
            commFetching && commRaw.isEmpty() -> "Loading wallpapers…"
            commRaw.isEmpty() -> "No mobile wallpapers found."
            else -> ""
        }
        status.visibility = if (status.text.isEmpty()) View.GONE else View.VISIBLE
        if (commRaw.isEmpty()) return
        addCommGrid(holder, commRaw, portrait = true)
    }

    private fun addCommGrid(holder: LinearLayout, list: List<CommunityWallpaper>, portrait: Boolean) {
        var cardIdx = 0
        list.chunked(2).forEach { pair ->
            val r = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                layoutParams = LinearLayout.LayoutParams(MATCH, WRAP).apply { bottomMargin = dp(18) }
            }
            for (col in 0..1) {
                if (col == 1) r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(dp(12), 1) })
                if (col < pair.size) {
                    val card = buildCommCard(pair[col], portrait)
                    revealCard(card, cardIdx++)
                    r.addView(card)
                } else r.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(0, 1, 1f) })
            }
            holder.addView(r)
        }
    }

    private fun buildCommCard(item: CommunityWallpaper, portrait: Boolean): View {
        val thumbH = if (portrait) dp(248) else dp(112)
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            attachPressScale(this)
            setOnClickListener {
                taste.record(item.title, 1.0)
                showCommunityPreviewDialog(item)
            }
        }
        val frame = FrameLayout(this).apply {
            background = rounded(CARD, 14)
            clipToOutline = true
            outlineProvider = roundRectProvider(14f)
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, thumbH)
        }
        frame.addView(img)
        card.addView(frame, LinearLayout.LayoutParams(MATCH, thumbH))
        fetchBitmap(item.thumbUrl, img)

        card.addView(TextView(this).apply {
            text = item.title
            setTextColor(WHITE)
            textSize = 13.5f
            letterSpacing = -0.01f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(dp(2), dp(8), dp(2), 0)
        })
        card.addView(TextView(this).apply {
            text = item.meta
            setTextColor(MUTED)
            textSize = 11f
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            setPadding(dp(2), dp(1), dp(2), dp(8))
        })

        val dlDone = isDownloaded(item)
        val dlBusy = downloadingIds.contains(item.id)
        val dlLabel = when {
            dlBusy -> dlProgressMap[item.id] ?: "Saving…"
            dlDone -> "Saved"
            else -> "Get"
        }
        val dlBtn = softButton(dlLabel, 0f, heightDp = 32, textSizeSp = 11.5f, enabled = !dlDone && !dlBusy) {
            downloadItem(item)
        }
        dlCardButtons[item.id] = dlBtn
        card.addView(dlBtn)
        return card
    }

    private fun showCommunityPreviewDialog(item: CommunityWallpaper) {
        val dlg = createBottomSheetDialog()

        val dm = resources.displayMetrics
        val iw = if (item.width > 0) item.width else 720
        val ih = if (item.height > 0) item.height else 1280
        val maxW = (dm.widthPixels * 0.86f).toInt()
        val maxH = (dm.heightPixels * 0.56f).toInt()
        var pw = maxW
        var ph = (maxW * ih / iw)
        if (ph > maxH) {
            ph = maxH
            pw = (maxH * iw / ih)
        }

        val sheet = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = GradientDrawable().apply {
                setColor(Color.parseColor("#18181B"))
                cornerRadii = floatArrayOf(
                    dp(24).toFloat(), dp(24).toFloat(),
                    dp(24).toFloat(), dp(24).toFloat(),
                    0f, 0f, 0f, 0f,
                )
            }
            setPadding(dp(18), dp(10), dp(18), dp(18) + bottomInsetPx)
            addView(View(this@MainActivity).apply {
                background = rounded(Color.parseColor("#38FFFFFF"), 999)
                layoutParams = LinearLayout.LayoutParams(dp(36), dp(4)).apply {
                    gravity = Gravity.CENTER_HORIZONTAL
                    bottomMargin = dp(14)
                }
            })
        }

        val frame = FrameLayout(this).apply {
            clipToOutline = true
            outlineProvider = roundRectProvider(14f)
        }
        val img = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            layoutParams = FrameLayout.LayoutParams(MATCH, MATCH)
        }
        frame.addView(img)
        fetchBitmap(item.thumbUrl, img)

        val localFile = File(File(filesDir, "community"), item.mediaFilename)

        var videoCleanup: (() -> Unit)? = null
        if (item.kind == "video") {
            val primaryUri = if (localFile.isFile) Uri.fromFile(localFile)
            else Uri.parse(item.previewVideoUrl ?: item.mediaUrl)
            val fbUri = if (localFile.isFile) null else item.previewFallbackUrl?.let { Uri.parse(it) }
            val loader = LogoLoaderView(this, dp(34), true).apply {
                layoutParams = FrameLayout.LayoutParams(dp(34), dp(34), Gravity.CENTER)
            }
            loader.start()
            attachTextureVideo(frame, primaryUri, fbUri, loader) { cleanup ->
                videoCleanup = cleanup
            }
            frame.addView(loader)
        }

        dlg.setOnDismissListener {
            videoCleanup?.invoke()
            videoCleanup = null
            if (activePreviewId == item.id) {
                activePreviewId = null
                activePreviewDlBtn = null
            }
        }

        sheet.addView(frame, LinearLayout.LayoutParams(pw, ph).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            bottomMargin = dp(16)
        })

        sheet.addView(TextView(this).apply {
            text = item.title
            setTextColor(WHITE)
            textSize = 18f
            letterSpacing = -0.02f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        })
        sheet.addView(TextView(this).apply {
            text = item.description.ifBlank { item.meta }
            setTextColor(MUTED)
            textSize = 12.5f
            setPadding(0, dp(4), 0, dp(16))
        })

        if (localFile.isFile) {
            val uri = Uri.fromFile(localFile).toString()
            val isApplied = if (item.kind == "static") {
                prefs.getString("applied_uri", null) == uri
            } else {
                isPurrallaxActive() && prefs.getString("applied_uri", null) == uri
            }
            sheet.addView(primaryButton(if (isApplied) "Applied" else "Set wallpaper", 0f, heightDp = 46, enabled = !isApplied) {
                selectedFile = localFile
                dlg.dismiss()
                if (item.kind == "static") applyStaticImageFile(localFile) else applyWallpaperUri(uri)
            })
        } else {
            val dlBusy = downloadingIds.contains(item.id)
            val pbtn = primaryButton(if (dlBusy) (dlProgressMap[item.id] ?: "Downloading…") else "Download to Library", 0f, heightDp = 46, enabled = !dlBusy) {
                downloadItem(item)
                dlg.dismiss()
            }
            activePreviewId = item.id
            activePreviewDlBtn = pbtn
            sheet.addView(pbtn)
        }

        if (item.sourcePage.isNotBlank()) {
            sheet.addView(View(this).apply { layoutParams = LinearLayout.LayoutParams(1, dp(8)) })
            sheet.addView(softButton("Open Source Page", 0f, heightDp = 40, textSizeSp = 12.5f) {
                try {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(item.sourcePage)))
                } catch (_: Exception) {}
            })
        }

        presentBottomSheet(dlg, sheet)
    }

    private fun updateDownloadButtonView(btn: TextView, item: CommunityWallpaper, label: String, enabled: Boolean, isPrimary: Boolean) {
        if (btn.text.toString() != label) btn.text = label
        if (btn.isEnabled != enabled) {
            btn.isEnabled = enabled
            if (isPrimary) {
                btn.setTextColor(if (enabled) BG else MUTED)
                btn.background = rounded(if (enabled) WHITE else Color.parseColor("#232327"), 999)
                btn.alpha = if (enabled) 1f else 0.72f
            } else {
                btn.setTextColor(if (enabled) FG else MUTED_DIM)
                btn.background = rounded(if (enabled) Color.parseColor("#252529") else Color.parseColor("#18181B"), 999)
                btn.alpha = 1f
            }
            btn.scaleX = 1f
            btn.scaleY = 1f
            if (enabled) {
                attachPressScale(btn)
                btn.setOnClickListener { downloadItem(item) }
            } else {
                btn.setOnTouchListener(null)
                btn.setOnClickListener(null)
            }
        }
    }

    private fun updateDownloadButtons(item: CommunityWallpaper) {
        val dlDone = isDownloaded(item)
        val dlBusy = downloadingIds.contains(item.id)
        val cardLabel = when {
            dlBusy -> dlProgressMap[item.id] ?: "Saving…"
            dlDone -> "Saved"
            else -> "Get"
        }
        val enabled = !dlDone && !dlBusy
        dlCardButtons[item.id]?.let { btn ->
            updateDownloadButtonView(btn, item, cardLabel, enabled, isPrimary = false)
        }
        if (activePreviewId == item.id) {
            activePreviewDlBtn?.let { pbtn ->
                val pLabel = when {
                    dlBusy -> dlProgressMap[item.id] ?: "Downloading…"
                    dlDone -> "Saved"
                    else -> "Download to Library"
                }
                updateDownloadButtonView(pbtn, item, pLabel, enabled, isPrimary = true)
            }
        }
    }

    private fun downloadItem(item: CommunityWallpaper) {
        if (isDownloaded(item) || !downloadingIds.add(item.id)) return
        taste.record(item.title, 6.0)
        dlProgressMap[item.id] = "0%"
        updateDownloadButtons(item)
        io.execute {
            try {
                val f = community.downloadWithProgress(item, File(filesDir, "community")) { pct, nowMb, _ ->
                    val lbl = if (pct >= 0) "$pct%" else String.format("%.1f MB", nowMb)
                    ui.post {
                        dlProgressMap[item.id] = lbl
                        if (downloadingIds.contains(item.id)) {
                            updateDownloadButtons(item)
                        }
                    }
                }
                ui.post {
                    downloadingIds.remove(item.id)
                    dlProgressMap.remove(item.id)
                    if (selectedFile == null) selectedFile = f
                    updateDownloadButtons(item)
                    Toast.makeText(this, "Saved \"${item.title}\" to Library", Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                ui.post {
                    downloadingIds.remove(item.id)
                    dlProgressMap.remove(item.id)
                    updateDownloadButtons(item)
                    Toast.makeText(this, "Download failed: ${e.message}", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    private fun fetchBitmap(url: String, img: ImageView) {
        val maxDim = thumbMaxDim()
        val ck = "$url:$maxDim"
        thumbCache.get(ck)?.let { img.setImageBitmap(it); return }
        io.execute {
            val bmp = downloadBitmap(url)
            if (bmp != null) {
                thumbCache.put(ck, bmp)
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
        val maxDim = thumbMaxDim()
        if (f.isFile) {
            decodeSampledFile(f.absolutePath, maxDim)?.let { return it }
        }
        return try {
            val c = URL(url).openConnection() as HttpURLConnection
            c.connectTimeout = 5000
            c.readTimeout = 10000
            val bytes = c.inputStream.readBytes()
            c.disconnect()
            FileOutputStream(f).use { it.write(bytes) }
            decodeSampledBytes(bytes, maxDim)
        } catch (_: Exception) {
            null
        }
    }

    private fun cacheSizeLabel(): String {
        val bytes = cacheDir.listFiles()?.sumOf { it.length() } ?: 0L
        return when {
            bytes >= 1024 * 1024 -> "%.1f MB".format(bytes / (1024f * 1024f))
            bytes >= 1024 -> "${bytes / 1024} KB"
            else -> "0 KB"
        }
    }

    private fun renderSettings() {
        val active = isPurrallaxActive()

        content.addView(sectionLabel("SERVICE"))
        val statusCard = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 16)
            setPadding(dp(16), dp(14), dp(16), dp(14))
            addView(LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
                addView(TextView(this@MainActivity).apply {
                    text = "Live wallpaper"
                    setTextColor(WHITE)
                    textSize = 14f
                    typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                })
                addView(TextView(this@MainActivity).apply {
                    text = if (active) "Running on home screen" else "Not set as active wallpaper"
                    setTextColor(MUTED)
                    textSize = 12f
                    setPadding(0, dp(2), 0, 0)
                })
            })
            addView(TextView(this@MainActivity).apply {
                text = if (active) "Active" else "Off"
                textSize = 11.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setTextColor(if (active) BG else MUTED)
                background = rounded(if (active) WHITE else Color.parseColor("#252529"), 999)
                setPadding(dp(11), dp(4), dp(11), dp(4))
            })
        }
        content.addView(statusCard)

        content.addView(sectionLabel("PLAYBACK"))
        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 16)
        }
        card.addView(toggleRow("Pause on battery saver", "pause_battery", false))
        card.addView(divider())
        card.addView(toggleRow("Eco frame skip (15 fps cap)", "eco_mode", false))
        card.addView(divider())
        val fpsRow = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(14), dp(16), dp(16))
            addView(TextView(this@MainActivity).apply {
                text = "Frame rate cap"
                setTextColor(WHITE)
                textSize = 14f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(0, 0, 0, dp(10))
            })
            val cur = prefs.getString("fps_cap", "Auto") ?: "Auto"
            addView(segmented(listOf("24" to "24", "30" to "30", "60" to "60", "Auto" to "Auto"), cur) {
                prefs.edit().putString("fps_cap", it).apply()
            })
        }
        card.addView(fpsRow)
        content.addView(card)

        content.addView(sectionLabel("PERFORMANCE"))
        val perfCard = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = rounded(SURFACE, 16)
        }
        perfCard.addView(toggleRow("Low-memory mode", "low_memory_mode", false))
        content.addView(perfCard)

        content.addView(sectionLabel("STORAGE"))
        val sizeText = TextView(this).apply {
            text = cacheSizeLabel()
            textSize = 12.5f
            setTextColor(MUTED)
        }
        val cacheRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(SURFACE, 16)
            setPadding(dp(16), dp(15), dp(16), dp(15))
            attachPressScale(this)
            addView(TextView(this@MainActivity).apply {
                text = "Clear thumbnail cache"
                setTextColor(WHITE)
                textSize = 14f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            })
            addView(sizeText)
            setOnClickListener {
                cacheDir.listFiles()?.forEach { it.delete() }
                thumbCache.evictAll()
                sizeText.text = cacheSizeLabel()
                Toast.makeText(this@MainActivity, "Cache cleared", Toast.LENGTH_SHORT).show()
            }
        }
        content.addView(cacheRow)

        content.addView(TextView(this).apply {
            text = "Purrallax · Blood core runtime"
            textSize = 11.5f
            gravity = Gravity.CENTER
            setTextColor(MUTED_DIM)
            setPadding(0, dp(28), 0, dp(8))
        })
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK_VIDEO && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            importLocalVideoToLibrary(uri)
        } else if (requestCode == REQ_SET_WALLPAPER) {
            awaitingPickerResult = false
            syncAppliedStatus(showToast = true, resultCode = resultCode)
        }
    }

    private fun importLocalVideoToLibrary(uri: Uri) {
        Toast.makeText(this, "Adding to Library…", Toast.LENGTH_SHORT).show()
        io.execute {
            try {
                val dir = File(filesDir, "community").apply { mkdirs() }
                var displayName = "video_${System.currentTimeMillis()}.mp4"
                contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                    if (c.moveToFirst()) {
                        val raw = c.getString(0)?.trim().orEmpty()
                        if (raw.isNotEmpty()) displayName = raw
                    }
                }
                val safe = displayName.replace(Regex("[^A-Za-z0-9._-]+"), "_").trim('_').ifBlank {
                    "video_${System.currentTimeMillis()}.mp4"
                }
                val dot = safe.lastIndexOf('.')
                val stem = if (dot > 0) safe.substring(0, dot) else safe
                val ext = if (dot > 0) safe.substring(dot) else ".mp4"
                var dst = File(dir, "$stem$ext")
                var n = 2
                while (dst.exists()) {
                    dst = File(dir, "${stem}_${n++}$ext")
                }
                val tmp = File(dir, "${dst.name}.part")
                val input = contentResolver.openInputStream(uri)
                    ?: throw IllegalStateException("Cannot read selected video")
                input.use { src ->
                    FileOutputStream(tmp).use { out ->
                        val buf = ByteArray(65536)
                        while (true) {
                            val r = src.read(buf)
                            if (r <= 0) break
                            out.write(buf, 0, r)
                        }
                    }
                }
                if (!tmp.renameTo(dst)) {
                    tmp.copyTo(dst, overwrite = true)
                    tmp.delete()
                }
                ui.post {
                    selectedFile = dst
                    if (currentTab == "library") {
                        renderLibrary()
                    } else {
                        switchTab("library")
                    }
                    Toast.makeText(this, "Added to Library", Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                ui.post {
                    Toast.makeText(this, "Could not import video: ${e.message}", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        if (prefs.getBoolean("low_memory_mode", false) &&
            (level >= TRIM_MEMORY_UI_HIDDEN || level >= TRIM_MEMORY_RUNNING_LOW)
        ) {
            thumbCache.evictAll()
            if (::headerBlur.isInitialized) headerBlur.release()
            if (::pillBlur.isInitialized) pillBlur.release()
        }
    }

    override fun onDestroy() {
        stopHeroVideo()
        thumbCache.evictAll()
        if (::headerBlur.isInitialized) headerBlur.release()
        if (::pillBlur.isInitialized) pillBlur.release()
        io.shutdownNow()
        super.onDestroy()
    }

    private fun revealCard(card: View, index: Int) {
        card.alpha = 0f
        card.translationY = dp(12).toFloat()
        val delay = (index * 30L).coerceAtMost(150L)
        card.animate()
            .alpha(1f)
            .translationY(0f)
            .setStartDelay(delay)
            .setDuration(240L)
            .setInterpolator(PathInterpolator(0.22f, 1f, 0.36f, 1f))
            .withEndAction { refreshBlurs() }
            .start()
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachBottomSheetDrag(dlg: Dialog, sheet: View) {
        val slideEase = PathInterpolator(0.22f, 1f, 0.36f, 1f)
        val baseDim = 0.68f
        val flingThreshold = 900f * resources.displayMetrics.density
        var downY = 0f
        var dragging = false
        var tracker: VelocityTracker? = null
        var dismissing = false

        sheet.translationY = dp(420).toFloat()
        sheet.alpha = 0f
        sheet.post {
            sheet.translationY = sheet.height.toFloat().coerceAtLeast(dp(360).toFloat())
            sheet.alpha = 1f
            sheet.animate()
                .translationY(0f)
                .setDuration(260L)
                .setInterpolator(slideEase)
                .start()
        }

        fun animateDismiss() {
            if (dismissing) return
            dismissing = true
            val off = sheet.height.toFloat().coerceAtLeast(dp(400).toFloat())
            sheet.animate()
                .translationY(off)
                .setDuration(190L)
                .setInterpolator(PathInterpolator(0.4f, 0f, 1f, 1f))
                .withEndAction { dlg.dismiss() }
                .start()
        }

        sheet.setOnTouchListener { v, ev ->
            if (dismissing) return@setOnTouchListener true
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.animate().cancel()
                    downY = ev.rawY
                    dragging = false
                    tracker?.recycle()
                    tracker = VelocityTracker.obtain().apply { addMovement(ev) }
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    tracker?.addMovement(ev)
                    val dy = ev.rawY - downY
                    if (!dragging && kotlin.math.abs(dy) > dp(4)) dragging = true
                    if (dragging) {
                        val ty = if (dy >= 0f) dy else dy * 0.10f
                        v.translationY = ty
                        val progress = (dy / v.height.coerceAtLeast(dp(240))).coerceIn(0f, 1f)
                        dlg.window?.setDimAmount(baseDim * (1f - progress * 0.85f))
                    }
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    tracker?.addMovement(ev)
                    tracker?.computeCurrentVelocity(1000)
                    val vy = tracker?.yVelocity ?: 0f
                    tracker?.recycle()
                    tracker = null
                    val dy = ev.rawY - downY
                    val distThresh = v.height.coerceAtLeast(dp(240)) * 0.25f
                    if (dragging && (dy > distThresh || vy > flingThreshold)) {
                        animateDismiss()
                    } else {
                        v.animate()
                            .translationY(0f)
                            .setDuration(280L)
                            .setInterpolator(PathInterpolator(0.22f, 1.12f, 0.36f, 1f))
                            .start()
                        dlg.window?.setDimAmount(baseDim)
                    }
                    dragging = false
                    true
                }
                else -> false
            }
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    private fun attachPressScale(v: View) {
        v.setOnTouchListener { view, ev ->
            when (ev.action) {
                MotionEvent.ACTION_DOWN -> view.animate()
                    .scaleX(0.965f)
                    .scaleY(0.965f)
                    .alpha(0.84f)
                    .setDuration(85L)
                    .start()
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> view.animate()
                    .scaleX(1f)
                    .scaleY(1f)
                    .alpha(1f)
                    .setDuration(190L)
                    .setInterpolator(PathInterpolator(0.22f, 1.25f, 0.36f, 1f))
                    .start()
            }
            false
        }
    }

    private fun segmented(opts: List<Pair<String, String>>, active: String, onPick: (String) -> Unit): View {
        val wrap = FrameLayout(this).apply {
            background = rounded(Color.parseColor("#18181B"), 999)
            setPadding(dp(3), dp(3), dp(3), dp(3))
        }
        val activePill = View(this).apply {
            background = rounded(Color.parseColor("#2E2E33"), 999)
            visibility = View.INVISIBLE
        }
        wrap.addView(activePill, FrameLayout.LayoutParams(dp(48), dp(28), Gravity.START or Gravity.CENTER_VERTICAL))

        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        var cur = active
        val views = mutableListOf<Pair<String, TextView>>()

        fun movePill(animate: Boolean) {
            val idx = opts.indexOfFirst { it.second == cur }.coerceAtLeast(0)
            bar.post {
                val tw = bar.width
                val th = bar.height
                if (tw <= 0 || th <= 0) return@post
                val sw = tw.toFloat() / opts.size
                val lp = activePill.layoutParams as FrameLayout.LayoutParams
                lp.width = sw.toInt()
                lp.height = th
                activePill.layoutParams = lp
                activePill.visibility = View.VISIBLE
                val tx = idx * sw
                if (!animate) {
                    activePill.translationX = tx
                } else {
                    ValueAnimator.ofFloat(activePill.translationX, tx).apply {
                        duration = 250L
                        interpolator = PathInterpolator(0.22f, 1.12f, 0.36f, 1f)
                        addUpdateListener { activePill.translationX = it.animatedValue as Float }
                        start()
                    }
                }
            }
        }

        for ((label, value) in opts) {
            val tv = TextView(this).apply {
                text = label
                textSize = 11.5f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                gravity = Gravity.CENTER
                setPadding(dp(6), dp(7), dp(6), dp(7))
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
                attachPressScale(this)
                setOnClickListener {
                    if (cur == value) return@setOnClickListener
                    cur = value
                    for ((v, t) in views) {
                        t.setTextColor(if (v == cur) WHITE else MUTED)
                    }
                    movePill(animate = true)
                    onPick(value)
                }
            }
            views.add(value to tv)
            tv.setTextColor(if (value == cur) WHITE else MUTED)
            bar.addView(tv)
        }
        wrap.addView(bar, FrameLayout.LayoutParams(MATCH, WRAP))
        movePill(animate = false)
        return wrap
    }

    private fun primaryButton(
        label: String,
        weight: Float,
        heightDp: Int = 42,
        enabled: Boolean = true,
        onClick: () -> Unit,
    ) = TextView(this).apply {
        text = label
        textSize = 13f
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(if (enabled) BG else MUTED)
        background = rounded(if (enabled) WHITE else Color.parseColor("#232327"), 999)
        alpha = if (enabled) 1f else 0.72f
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(heightDp), weight)
        else LinearLayout.LayoutParams(MATCH, dp(heightDp))
        isEnabled = enabled
        if (enabled) {
            attachPressScale(this)
            setOnClickListener { onClick() }
        }
    }

    private fun primaryPillButton(
        label: String,
        heightDp: Int = 42,
        horizontalPadDp: Int = 20,
        onClick: () -> Unit,
    ) = TextView(this).apply {
        text = label
        textSize = 13.5f
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(BG)
        background = rounded(WHITE, 999)
        setPadding(dp(horizontalPadDp), 0, dp(horizontalPadDp), 0)
        attachPressScale(this)
        setOnClickListener { onClick() }
    }

    private fun softButton(
        label: String,
        weight: Float,
        heightDp: Int = 34,
        textSizeSp: Float = 12f,
        horizontalPadDp: Int = 12,
        enabled: Boolean = true,
        onClick: () -> Unit,
    ) = TextView(this).apply {
        text = label
        textSize = textSizeSp
        gravity = Gravity.CENTER
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setTextColor(if (enabled) FG else MUTED_DIM)
        background = rounded(if (enabled) Color.parseColor("#252529") else Color.parseColor("#18181B"), 999)
        setPadding(dp(horizontalPadDp), 0, dp(horizontalPadDp), 0)
        layoutParams = if (weight > 0f) LinearLayout.LayoutParams(0, dp(heightDp), weight)
        else LinearLayout.LayoutParams(MATCH, dp(heightDp))
        isEnabled = enabled
        if (enabled) {
            attachPressScale(this)
            setOnClickListener { onClick() }
        }
    }

    private fun toggleRow(label: String, key: String, defaultVal: Boolean) =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(16), dp(14), dp(16), dp(14))
            addView(TextView(this@MainActivity).apply {
                text = label
                setTextColor(WHITE)
                textSize = 14f
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                layoutParams = LinearLayout.LayoutParams(0, WRAP, 1f)
            })
            val sw = StudioToggle(this@MainActivity, prefs.getBoolean(key, defaultVal)) { checked ->
                prefs.edit().putBoolean(key, checked).apply()
            }
            addView(sw, LinearLayout.LayoutParams(dp(44), dp(25)))
        }

    private fun divider() = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, 1).apply {
            leftMargin = dp(16)
            rightMargin = dp(16)
        }
        setBackgroundColor(Color.parseColor("#12FFFFFF"))
    }

    private fun sectionLabel(text: String) = TextView(this).apply {
        this.text = text
        setTextColor(MUTED_DIM)
        textSize = 11f
        letterSpacing = 0.06f
        typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        setPadding(dp(4), dp(18), dp(4), dp(8))
    }

    private fun TextView.lineSpacingExtra(extra: Float) {
        setLineSpacing(extra, 1f)
    }

    private fun rounded(fill: Int, radiusDp: Int, stroke: Int? = null) = GradientDrawable().apply {
        setColor(fill)
        cornerRadius = dp(radiusDp).toFloat()
        if (stroke != null) setStroke(dp(1), stroke)
    }

    private fun roundRectProvider(radiusDp: Float) = object : ViewOutlineProvider() {
        override fun getOutline(view: View, outline: Outline) {
            outline.setRoundRect(0, 0, view.width, view.height, radiusDp * resources.displayMetrics.density)
        }
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    /** Flat iOS-inspired charcoal/white toggle switch (zero stock Material chrome). */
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
                animate().scaleX(0.92f).scaleY(0.92f).setDuration(75L).withEndAction {
                    animate().scaleX(1f).scaleY(1f).setDuration(130L)
                        .setInterpolator(PathInterpolator(0.22f, 1f, 0.36f, 1f)).start()
                }.start()
                anim?.cancel()
                anim = ValueAnimator.ofFloat(pos, if (checked) 1f else 0f).apply {
                    duration = 175L
                    interpolator = PathInterpolator(0.22f, 1f, 0.36f, 1f)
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
            paint.style = Paint.Style.FILL
            paint.color = blendColor(Color.parseColor("#2B2B30"), WHITE, pos)
            rect.set(0f, 0f, w, h)
            canvas.drawRoundRect(rect, r, r, paint)

            val pad = h * 0.14f
            val tr = r - pad
            val cx = r + (w - 2f * r) * pos
            paint.color = blendColor(Color.parseColor("#9A9CA0"), BG, pos)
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

    /** Vector search magnifier icon. */
    private class SearchIconView(context: Context) : View(context) {
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeCap = Paint.Cap.ROUND
            color = MUTED
        }

        override fun onDraw(canvas: Canvas) {
            val s = minOf(width, height) / 24f
            canvas.save()
            canvas.scale(s, s)
            paint.strokeWidth = 2f
            canvas.drawCircle(11f, 11f, 7f, paint)
            canvas.drawLine(16.2f, 16.2f, 20.5f, 20.5f, paint)
            canvas.restore()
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
            paint.strokeWidth = if (active) 2.0f else 1.75f
            paint.color = if (active) WHITE else MUTED
            when (kind) {
                "library" -> {
                    canvas.drawRoundRect(3f, 3f, 21f, 21f, 2.5f, 2.5f, paint)
                    canvas.drawCircle(8.5f, 8.5f, 1.5f, paint)
                    val p = Path().apply {
                        moveTo(21f, 15f)
                        lineTo(16f, 10f)
                        lineTo(5f, 21f)
                    }
                    canvas.drawPath(p, paint)
                }
                "community" -> {
                    canvas.drawCircle(12f, 12f, 9.2f, paint)
                    canvas.drawLine(2.8f, 12f, 21.2f, 12f, paint)
                    canvas.drawOval(8.2f, 2.8f, 15.8f, 21.2f, paint)
                }
                "settings" -> {
                    canvas.drawCircle(12f, 12f, 3f, paint)
                    canvas.drawCircle(12f, 12f, 7.2f, paint)
                    for (deg in 0 until 360 step 45) {
                        val rad = Math.toRadians(deg.toDouble())
                        val x1 = (12.0 + Math.cos(rad) * 7.2).toFloat()
                        val y1 = (12.0 + Math.sin(rad) * 7.2).toFloat()
                        val x2 = (12.0 + Math.cos(rad) * 10.0).toFloat()
                        val y2 = (12.0 + Math.sin(rad) * 10.0).toFloat()
                        canvas.drawLine(x1, y1, x2, y2, paint)
                    }
                }
            }
            canvas.restore()
        }
    }

    /**
     * Real-content frosted glass backdrop sampling a sibling `source` view at 1/6 scale.
     * Uses GPU `RenderEffect.createBlurEffect` on Android 12+ and bilinear downsampled
     * blur fallback on Android 9-11. Zero recursion since `source` is a sibling.
     */
    private class FrostedBlurView(
        context: Context,
        private val source: View,
        private val tintColor: Int,
    ) : View(context) {
        private var cacheBmp: Bitmap? = null
        private var cacheCanvas: Canvas? = null
        private var pixels: IntArray? = null
        private var scratch: IntArray? = null
        private val srcLoc = IntArray(2)
        private val myLoc = IntArray(2)
        private val dstRect = RectF()
        private val bmpPaint = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG)
        private var drawing = false
        private val scale = 0.25f

        init {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                // 0.25x downscale * 10px blur = ~40px silky frosted glass bokeh (no readable ghost text!)
                setRenderEffect(RenderEffect.createBlurEffect(10f, 10f, Shader.TileMode.CLAMP))
            }
        }

        fun refresh() {
            if (alpha > 0.01f && width > 0 && height > 0) invalidate()
        }

        private fun boxBlurPass(bmp: Bitmap, radius: Int) {
            val w = bmp.width
            val h = bmp.height
            val n = w * h
            if (pixels == null || pixels!!.size != n) {
                pixels = IntArray(n)
                scratch = IntArray(n)
            }
            val src = pixels!!
            val tmp = scratch!!
            bmp.getPixels(src, 0, w, 0, 0, w, h)
            val div = radius * 2 + 1
            for (pass in 0..1) {
                // Horizontal pass
                for (y in 0 until h) {
                    val row = y * w
                    var sr = 0; var sg = 0; var sb = 0
                    for (dx in -radius..radius) {
                        val px = src[row + dx.coerceIn(0, w - 1)]
                        sr += (px shr 16) and 0xFF
                        sg += (px shr 8) and 0xFF
                        sb += px and 0xFF
                    }
                    for (x in 0 until w) {
                        tmp[row + x] = (0xFF shl 24) or ((sr / div) shl 16) or ((sg / div) shl 8) or (sb / div)
                        val oldPx = src[row + (x - radius).coerceIn(0, w - 1)]
                        val newPx = src[row + (x + radius + 1).coerceIn(0, w - 1)]
                        sr += ((newPx shr 16) and 0xFF) - ((oldPx shr 16) and 0xFF)
                        sg += ((newPx shr 8) and 0xFF) - ((oldPx shr 8) and 0xFF)
                        sb += (newPx and 0xFF) - (oldPx and 0xFF)
                    }
                }
                // Vertical pass
                for (x in 0 until w) {
                    var sr = 0; var sg = 0; var sb = 0
                    for (dy in -radius..radius) {
                        val px = tmp[dy.coerceIn(0, h - 1) * w + x]
                        sr += (px shr 16) and 0xFF
                        sg += (px shr 8) and 0xFF
                        sb += px and 0xFF
                    }
                    for (y in 0 until h) {
                        src[y * w + x] = (0xFF shl 24) or ((sr / div) shl 16) or ((sg / div) shl 8) or (sb / div)
                        val oldPx = tmp[(y - radius).coerceIn(0, h - 1) * w + x]
                        val newPx = tmp[(y + radius + 1).coerceIn(0, h - 1) * w + x]
                        sr += ((newPx shr 16) and 0xFF) - ((oldPx shr 16) and 0xFF)
                        sg += ((newPx shr 8) and 0xFF) - ((oldPx shr 8) and 0xFF)
                        sb += (newPx and 0xFF) - (oldPx and 0xFF)
                    }
                }
            }
            bmp.setPixels(src, 0, w, 0, 0, w, h)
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
                // Draw ScrollView's child directly with explicit -scrollX/-scrollY so software Canvas
                // always tracks live scroll offset (never freezing at scrollY=0!).
                val child = (source as? ViewGroup)?.getChildAt(0) ?: source
                source.getLocationInWindow(srcLoc)
                getLocationInWindow(myLoc)
                val cx = if (child !== source) child.left + child.translationX else 0f
                val cy = if (child !== source) child.top + child.translationY else 0f
                val dx = (srcLoc[0] - myLoc[0]).toFloat() - source.scrollX + cx
                val dy = (srcLoc[1] - myLoc[1]).toFloat() - source.scrollY + cy
                c.save()
                c.drawColor(BG)
                c.scale(scale, scale)
                c.translate(dx, dy)
                child.draw(c)
                c.restore()
                if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
                    boxBlurPass(bmp, 6)
                }
            } catch (_: Throwable) {
                c.drawColor(BG)
            } finally {
                drawing = false
            }

            dstRect.set(0f, 0f, width.toFloat(), height.toFloat())
            canvas.drawBitmap(bmp, null, dstRect, bmpPaint)
            canvas.drawColor(tintColor)
        }

        fun release() {
            cacheBmp?.recycle()
            cacheBmp = null
            cacheCanvas = null
            pixels = null
            scratch = null
        }

        override fun onDetachedFromWindow() {
            release()
            super.onDetachedFromWindow()
        }
    }

    companion object {
        private const val MATCH = ViewGroup.LayoutParams.MATCH_PARENT
        private const val WRAP = ViewGroup.LayoutParams.WRAP_CONTENT
        private const val REQ_PICK_VIDEO = 1001
        private const val REQ_SET_WALLPAPER = 1002
        private val BG = Color.parseColor("#0F0F11")
        private val SURFACE = Color.parseColor("#18181B")
        private val CARD = Color.parseColor("#1C1C20")
        private val FG = Color.parseColor("#E5E1E4")
        private val WHITE = Color.parseColor("#F5F5F7")
        private val MUTED = Color.parseColor("#8E9196")
        private val MUTED_DIM = Color.parseColor("#63666B")
    }
}
