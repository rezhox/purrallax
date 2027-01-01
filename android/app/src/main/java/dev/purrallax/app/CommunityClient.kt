package dev.purrallax.app

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.util.Calendar
import kotlin.math.pow

enum class DiscoverSource { WALLHAVEN, MOTIONBGS }

data class CommunityWallpaper(
    val id: String,
    val title: String,
    val source: DiscoverSource,
    val kind: String, // "static" or "video"
    val width: Int,
    val height: Int,
    val aspect: String,
    val meta: String,
    val description: String,
    val sourcePage: String,
    val mediaFilename: String,
    val mediaUrl: String,
    val fallbackUrl: String? = null,
    val thumbUrl: String,
    val previewVideoUrl: String? = null,
    val previewFallbackUrl: String? = null,
    val fileSizeBytes: Long = 0L,
) {
    fun resLabel(): String = when {
        width > 0 && height > 0 -> "${width}×${height}"
        kind == "video" -> "Mobile HD MP4"
        else -> ""
    }
}

/**
 * Pure local evolving taste engine (mirrors desktop ui/clay/purr_sys.c).
 * Tracks tag preferences across 4 time-of-day buckets with daily 0.95^days decay.
 */
class TasteEngine(context: Context) {
    private val prefs = context.getSharedPreferences("purrallax_taste", Context.MODE_PRIVATE)
    private val tags = mutableMapOf<String, Double>()
    private val tod = Array(4) { mutableMapOf<String, Double>() }
    private var lastDecayMs = 0L
    private var totalEvents = 0

    private val stopWords = setOf(
        "the", "and", "for", "with", "from", "live", "wallpaper", "wallpapers",
        "wallhaven", "motionbgs", "mobile", "phone", "video", "image", "mp4",
        "1080p", "2160p", "720x1280", "1080x1920", "hd", "4k", "fps", "curtains",
    )

    init {
        load()
    }

    private fun bucket(): Int {
        val h = Calendar.getInstance().get(Calendar.HOUR_OF_DAY)
        return when {
            h in 5..11 -> 0
            h in 12..16 -> 1
            h in 17..20 -> 2
            else -> 3
        }
    }

    private fun load() {
        val raw = prefs.getString("taste_json", null) ?: return
        try {
            val o = JSONObject(raw)
            lastDecayMs = o.optLong("last_decay", 0L)
            totalEvents = o.optInt("events", 0)
            o.optJSONObject("tags")?.let { jt ->
                jt.keys().forEach { k -> tags[k] = jt.optDouble(k, 0.0) }
            }
            o.optJSONArray("tod")?.let { arr ->
                for (i in 0 until minOf(4, arr.length())) {
                    val jo = arr.optJSONObject(i) ?: continue
                    jo.keys().forEach { k -> tod[i][k] = jo.optDouble(k, 0.0) }
                }
            }
            applyDecay()
        } catch (_: Exception) {}
    }

    private fun save() {
        try {
            val jt = JSONObject()
            tags.forEach { (k, v) -> if (v >= 0.05) jt.put(k, v) }
            val ja = JSONArray()
            for (i in 0..3) {
                val jo = JSONObject()
                tod[i].forEach { (k, v) -> if (v >= 0.05) jo.put(k, v) }
                ja.put(jo)
            }
            val root = JSONObject()
                .put("last_decay", lastDecayMs)
                .put("events", totalEvents)
                .put("tags", jt)
                .put("tod", ja)
            prefs.edit().putString("taste_json", root.toString()).apply()
        } catch (_: Exception) {}
    }

    private fun applyDecay() {
        val now = System.currentTimeMillis()
        if (lastDecayMs <= 0L) {
            lastDecayMs = now
            return
        }
        val days = (now - lastDecayMs) / 86_400_000.0
        if (days < 0.5) return
        val factor = 0.95.pow(days)
        tags.entries.forEach { it.setValue(it.value * factor) }
        tags.entries.removeIf { it.value < 0.05 }
        for (i in 0..3) {
            tod[i].entries.forEach { it.setValue(it.value * factor) }
            tod[i].entries.removeIf { it.value < 0.05 }
        }
        lastDecayMs = now
    }

    private fun extractTokens(text: String): List<String> =
        text.lowercase()
            .split(Regex("[^a-z0-9]+"))
            .filter { it.length >= 3 && !stopWords.contains(it) && !it.all(Char::isDigit) }
            .distinct()

    fun record(text: String, weight: Double) {
        val toks = extractTokens(text)
        if (toks.isEmpty()) return
        applyDecay()
        val b = bucket()
        for (t in toks) {
            tags[t] = (tags[t] ?: 0.0) + weight
            tod[b][t] = (tod[b][t] ?: 0.0) + weight
        }
        totalEvents++
        save()
    }

    fun topTag(): String? {
        val b = bucket()
        val scored = tags.entries.map { (k, v) -> k to (v + (tod[b][k] ?: 0.0) * 0.6) }
        return scored.maxByOrNull { it.second }?.takeIf { it.second >= 1.5 }?.first
    }

    fun rank(items: List<CommunityWallpaper>): List<CommunityWallpaper> {
        if (tags.isEmpty()) return items
        val b = bucket()
        return items.sortedByDescending { item ->
            extractTokens(item.title).sumOf { tok ->
                (tags[tok] ?: 0.0) + (tod[b][tok] ?: 0.0) * 0.6
            }
        }
    }
}

/**
 * Direct client for Wallhaven (portrait) and MotionBGs (mobile portrait MP4).
 * Zero intermediate backend or Purrallax community catalog required.
 */
class CommunityClient {
    private val ua = "Mozilla/5.0 Purrallax/0.6"

    private fun titleToFilename(title: String, ext: String): String {
        val clean = title.trim()
            .replace(Regex("[/\\\\:*?\"<>|]+"), "")
            .replace(Regex("\\s+"), " ")
            .take(80)
            .ifBlank { "wallpaper" }
        return "$clean.$ext"
    }

    private fun httpGetText(url: String, timeoutMs: Int = 12000): String {
        val conn = URL(url).openConnection() as HttpURLConnection
        conn.connectTimeout = 7000
        conn.readTimeout = timeoutMs
        conn.instanceFollowRedirects = true
        conn.setRequestProperty("User-Agent", ua)
        try {
            return conn.inputStream.bufferedReader(Charsets.UTF_8).readText()
        } finally {
            conn.disconnect()
        }
    }

    fun fetch(source: DiscoverSource, query: String, page: Int): List<CommunityWallpaper> {
        return when (source) {
            DiscoverSource.WALLHAVEN -> fetchWallhavenPortrait(query, page)
            DiscoverSource.MOTIONBGS -> fetchMotionBgsMobile(query, page)
        }
    }

    private fun fetchWallhavenPortrait(query: String, page: Int): List<CommunityWallpaper> {
        val q = query.trim()
        val enc = URLEncoder.encode(q, "UTF-8")
        val url = if (q.isNotEmpty()) {
            "https://wallhaven.cc/api/v1/search?q=$enc&ratios=portrait&purity=100&sorting=relevance&page=$page"
        } else {
            "https://wallhaven.cc/api/v1/search?ratios=portrait&purity=100&sorting=toplist&page=$page"
        }
        val text = httpGetText(url, 15000)
        val arr = JSONObject(text).optJSONArray("data") ?: return emptyList()
        val out = mutableListOf<CommunityWallpaper>()
        for (i in 0 until arr.length()) {
            val o = arr.optJSONObject(i) ?: continue
            val id = o.optString("id")
            val path = o.optString("path")
            if (id.isBlank() || path.isBlank()) continue
            val w = o.optInt("dimension_x", 0)
            val h = o.optInt("dimension_y", 0)
            val res = o.optString("resolution", if (w > 0 && h > 0) "${w}×${h}" else "Portrait")
            val ratio = o.optString("ratio", "")
            val fsize = o.optLong("file_size", 0L)
            val mb = if (fsize > 0L) String.format("%.1f MB", fsize / (1024.0 * 1024.0)) else ""
            val views = o.optInt("views", 0)
            val favs = o.optInt("favorites", 0)
            val cat = o.optString("category", "General").replaceFirstChar { it.uppercase() }
            val thumbs = o.optJSONObject("thumbs")
            val thumb = thumbs?.optString("large").orEmpty()
                .ifBlank { thumbs?.optString("small").orEmpty() }
                .ifBlank { path }
            val ext = when {
                path.endsWith(".png", ignoreCase = true) -> "png"
                path.endsWith(".webp", ignoreCase = true) -> "webp"
                else -> "jpg"
            }
            val title = "Wallhaven $id"
            val meta = "Wallhaven · $res"
            val desc = buildString {
                append(cat).append(" · ").append(res)
                if (ratio.isNotBlank()) append(" (").append(ratio).append(")")
                if (mb.isNotBlank()) append(" · ").append(mb)
                if (views > 0 || favs > 0) append("\n").append(views).append(" views · ").append(favs).append(" favorites")
            }
            out.add(
                CommunityWallpaper(
                    id = "wh-$id",
                    title = title,
                    source = DiscoverSource.WALLHAVEN,
                    kind = "static",
                    width = w,
                    height = h,
                    aspect = "portrait",
                    meta = meta,
                    description = desc,
                    sourcePage = o.optString("url", "https://wallhaven.cc/w/$id"),
                    mediaFilename = titleToFilename(title, ext),
                    mediaUrl = path,
                    thumbUrl = thumb,
                    fileSizeBytes = fsize,
                ),
            )
        }
        return out
    }

    private fun fetchMotionBgsMobile(query: String, page: Int): List<CommunityWallpaper> {
        val q = query.trim().lowercase()
        if (q.isNotEmpty()) {
            // MotionBGs /search returns desktop cards; scan mobile pages directly so search always returns portrait MP4s!
            val matches = mutableListOf<CommunityWallpaper>()
            val seen = mutableSetOf<String>()
            for (p in 1..4) {
                val url = if (p == 1) "https://motionbgs.com/mobile/" else "https://motionbgs.com/mobile/$p/"
                val html = try { httpGetText(url, 14000) } catch (_: Exception) { continue }
                for (it in parseMotionBgsMobile(html)) {
                    if (seen.add(it.id) && (it.title.lowercase().contains(q) || it.sourcePage.lowercase().contains(q))) {
                        matches.add(it)
                    }
                }
            }
            return matches
        }
        val url = if (page <= 1) "https://motionbgs.com/mobile/" else "https://motionbgs.com/mobile/$page/"
        val html = httpGetText(url, 18000)
        return parseMotionBgsMobile(html)
    }

    private fun parseMotionBgsMobile(html: String): List<CommunityWallpaper> {
        val out = mutableListOf<CommunityWallpaper>()
        val seen = mutableSetOf<String>()
        val cardRe = Regex("""<a\b[^>]*href=["']?/mobile/([a-z0-9-]+)["']?[^>]*>(.*?)</a>""", setOf(RegexOption.DOT_MATCHES_ALL, RegexOption.IGNORE_CASE))
        val mediaRe = Regex("""/i/c/[^"' >]*media/(\d+)/([^/"' >.]+)(?:\.720x1280)?\.jpg""", RegexOption.IGNORE_CASE)
        val thumbRe = Regex("""/i/c/235x418/media/\d+/[^"' >]+\.jpg""", RegexOption.IGNORE_CASE)
        val titleRe = Regex("""<span\s+class=["']?ttl["']?[^>]*>([^<]+)</span>""", RegexOption.IGNORE_CASE)
        for (cm in cardRe.findAll(html)) {
            val slug = cm.groupValues[1]
            val body = cm.groupValues[2]
            val mm = mediaRe.find(body) ?: continue
            val id = mm.groupValues[1]
            if (!seen.add(id)) continue
            val rawTitle = titleRe.find(body)?.groupValues?.get(1)?.trim()
                ?.replace("&#39;", "'")?.replace("&amp;", "&")?.replace("&quot;", "\"")
            val title = rawTitle?.ifBlank { null }
                ?: slug.replace('-', ' ').split(' ').joinToString(" ") { w -> w.replaceFirstChar { it.uppercase() } }
            val thumbPath = thumbRe.find(body)?.value ?: mm.value
            val thumb = "https://motionbgs.com$thumbPath"
            val dlUrl = "https://motionbgs.com/dl/mhd/$id"
            val prevUrl = "https://motionbgs.com/media/$id/$slug.720x1280.mp4"
            val prevFb = "https://motionbgs.com/media/$id/$slug.304x540.mp4"
            out.add(
                CommunityWallpaper(
                    id = "mb-$id",
                    title = title,
                    source = DiscoverSource.MOTIONBGS,
                    kind = "video",
                    width = 720,
                    height = 1280,
                    aspect = "portrait",
                    meta = "MotionBGs · Mobile MP4",
                    description = "Portrait animated MP4 wallpaper from MotionBGs.\nFormat: 720×1280 Mobile HD · Direct looping preview",
                    sourcePage = "https://motionbgs.com/mobile/$slug",
                    mediaFilename = titleToFilename(title, "mp4"),
                    mediaUrl = dlUrl,
                    fallbackUrl = prevUrl,
                    thumbUrl = thumb,
                    previewVideoUrl = prevUrl,
                    previewFallbackUrl = prevFb,
                ),
            )
        }
        return out
    }

    fun downloadWithProgress(
        item: CommunityWallpaper,
        destDir: File,
        onProgress: (pct: Int, nowMb: Double, totalMb: Double) -> Unit,
    ): File {
        destDir.mkdirs()
        val out = File(destDir, item.mediaFilename)
        val tmp = File(destDir, "${item.mediaFilename}.tmp")
        val urls = listOfNotNull(item.mediaUrl, item.fallbackUrl)
        var lastErr: Exception? = null
        for (u in urls) {
            try {
                val conn = URL(u).openConnection() as HttpURLConnection
                conn.connectTimeout = 8000
                conn.readTimeout = 30000
                conn.instanceFollowRedirects = true
                conn.setRequestProperty("User-Agent", ua)
                try {
                    if (conn.responseCode !in 200..299) {
                        throw IllegalStateException("HTTP ${conn.responseCode}")
                    }
                    val total = conn.contentLengthLong.takeIf { it > 0 } ?: item.fileSizeBytes
                    val buf = ByteArray(16 * 1024)
                    var readTotal = 0L
                    var lastEmit = 0L
                    conn.inputStream.use { inp ->
                        FileOutputStream(tmp).use { outStream ->
                            while (true) {
                                val n = inp.read(buf)
                                if (n <= 0) break
                                outStream.write(buf, 0, n)
                                readTotal += n
                                val now = System.currentTimeMillis()
                                if (now - lastEmit >= 120L) {
                                    lastEmit = now
                                    val pct = if (total > 0) ((readTotal * 100L) / total).toInt().coerceIn(0, 99) else -1
                                    onProgress(pct, readTotal / (1024.0 * 1024.0), if (total > 0) total / (1024.0 * 1024.0) else 0.0)
                                }
                            }
                        }
                    }
                    if (tmp.length() < 4096L) throw IllegalStateException("Incomplete download")
                    if (!tmp.renameTo(out)) {
                        tmp.copyTo(out, overwrite = true)
                        tmp.delete()
                    }
                    val mb = out.length() / (1024.0 * 1024.0)
                    onProgress(100, mb, mb)
                    return out
                } finally {
                    conn.disconnect()
                }
            } catch (e: Exception) {
                tmp.delete()
                lastErr = e
            }
        }
        throw lastErr ?: IllegalStateException("Download failed")
    }
}
