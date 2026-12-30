package dev.purrallax.app

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.MessageDigest
import android.util.Base64

data class CommunityWallpaper(
    val id: String,
    val title: String,
    val author: String,
    val kind: String,
    val mediaFilename: String,
    val mediaUrl: String?,
    val mediaSha256: String,
    val depthFilename: String?,
    val depthUrl: String?,
    val depthSha256: String?,
    val thumbUrl: String?,
)

/**
 * Real Community Wallpapers HTTP client supporting BOTH:
 * - GitHub Method A static feed (`index.json` + GitHub Release assets, $0 hosting)
 * - Self-hosted `community_server/server.py`
 * SHA-256 verified downloads.
 */
class CommunityClient(private val baseUrlProvider: () -> String) {
    private fun base(): String = baseUrlProvider().trimEnd('/')
    private fun isFeed(b: String): Boolean = b.endsWith(".json") || b.contains("raw.githubusercontent.com")

    fun list(query: String = "", kind: String = "all"): List<CommunityWallpaper> {
        val b = base()
        val url = if (isFeed(b)) {
            b
        } else {
            val q = URLEncoder.encode(query, "UTF-8")
            val k = URLEncoder.encode(kind, "UTF-8")
            "$b/api/wallpapers?q=$q&kind=$k"
        }
        val conn = URL(url).openConnection() as HttpURLConnection
        conn.connectTimeout = 5000
        conn.readTimeout = 8000
        try {
            val text = conn.inputStream.bufferedReader().readText()
            val arr: JSONArray = JSONObject(text).optJSONArray("wallpapers") ?: return emptyList()
            val qLow = query.trim().lowercase()
            return (0 until arr.length()).map { i ->
                val o = arr.getJSONObject(i)
                CommunityWallpaper(
                    id = o.getString("id"),
                    title = o.getString("title"),
                    author = o.optString("author", "anon"),
                    kind = o.optString("kind", "static"),
                    mediaFilename = o.getString("media_filename"),
                    mediaUrl = if (o.isNull("media_url")) null else o.optString("media_url").ifBlank { null },
                    mediaSha256 = o.optString("media_sha256", ""),
                    depthFilename = if (o.isNull("depth_filename")) null else o.optString("depth_filename").ifBlank { null },
                    depthUrl = if (o.isNull("depth_url")) null else o.optString("depth_url").ifBlank { null },
                    depthSha256 = if (o.isNull("depth_sha256")) null else o.optString("depth_sha256").ifBlank { null },
                    thumbUrl = if (o.isNull("thumb_url")) null else o.optString("thumb_url").ifBlank { null },
                )
            }.filter {
                (kind == "all" || it.kind == kind) &&
                    (qLow.isEmpty() || it.title.lowercase().contains(qLow) || it.author.lowercase().contains(qLow))
            }
        } finally {
            conn.disconnect()
        }
    }

    fun upload(title: String, author: String, kind: String, mediaFile: File): CommunityWallpaper {
        val raw = mediaFile.readBytes()
        val payload = JSONObject()
            .put("title", title.take(80))
            .put("author", author.ifBlank { "android" }.take(40))
            .put("kind", kind)
            .put("media_filename", mediaFile.name)
            .put("media_b64", Base64.encodeToString(raw, Base64.NO_WRAP))
            .toString()
            .toByteArray(Charsets.UTF_8)

        val conn = URL("${base()}/api/wallpapers").openConnection() as HttpURLConnection
        conn.requestMethod = "POST"
        conn.doOutput = true
        conn.connectTimeout = 5000
        conn.readTimeout = 20000
        conn.setRequestProperty("Content-Type", "application/json")
        try {
            conn.outputStream.use { it.write(payload) }
            val o = JSONObject(conn.inputStream.bufferedReader().readText())
            return CommunityWallpaper(
                id = o.getString("id"),
                title = o.getString("title"),
                author = o.optString("author", author),
                kind = o.optString("kind", kind),
                mediaFilename = o.getString("media_filename"),
                mediaUrl = if (o.isNull("media_url")) null else o.optString("media_url").ifBlank { null },
                mediaSha256 = o.optString("media_sha256", ""),
                depthFilename = null,
                depthUrl = null,
                depthSha256 = null,
                thumbUrl = null,
            )
        } finally {
            conn.disconnect()
        }
    }

    fun download(item: CommunityWallpaper, destDir: File): File {
        destDir.mkdirs()
        val dlUrl = item.mediaUrl ?: "${base()}/api/wallpapers/${item.id}/media"
        val conn = URL(dlUrl).openConnection() as HttpURLConnection
        conn.connectTimeout = 5000
        conn.readTimeout = 30000
        try {
            val bytes = conn.inputStream.readBytes()
            if (item.mediaSha256.isNotEmpty() && sha256(bytes) != item.mediaSha256) {
                throw IllegalStateException("SHA-256 checksum mismatch")
            }
            val out = File(destDir, item.mediaFilename)
            out.writeBytes(bytes)
            return out
        } finally {
            conn.disconnect()
        }
    }

    private fun sha256(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
}
