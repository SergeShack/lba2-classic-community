package org.lbalab.lba2cc.ds

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Matrix
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import org.lbalab.lba2cc.DsLink
import java.nio.ByteBuffer
import java.nio.ByteOrder
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.sin
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

/**
 * The local map: the engine's picture of the scene seen from above
 * (SOURCES/DS_MAP.CPP), turned so that up is the way the top screen looks,
 * with the hero's arrow and the other actors over it.
 */
object LocalMap {
    /** The picture's asset id and its scale: 4 pixels a brick, 128 world units a pixel; up to 768 a side outdoors. */
    const val ASSET = 250
    const val UNITS_PER_PX = 128f
    const val BRICK = 512f

    private const val MAX_SIDE = 768
    private val buffer: ByteBuffer = ByteBuffer.allocateDirect(MAX_SIDE * MAX_SIDE * 4).order(ByteOrder.nativeOrder())
    private val ints = IntArray(MAX_SIDE * MAX_SIDE)

    fun load(): ImageBitmap? {
        val size = IntArray(2)
        if (DsLink.asset(ASSET, buffer, size) == 0) return null
        val (w, h) = size[0] to size[1]
        if (w <= 0 || h <= 0 || w * h > ints.size) return null
        buffer.rewind()
        buffer.asIntBuffer().get(ints, 0, w * h)
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        bmp.setPixels(ints, 0, w, 0, 0, w, h)
        return bmp.asImageBitmap()
    }
}

private val HeroGold = Color(0xFFFADC78)
private val ActorMark = Color(0xFFE07858)
private val PushMark = Color(0xFFB0B0B0)
private val Outline = Color(0xFF101418)

/** Never more than this many bricks top to bottom: a whole island square would be too small to read. */
private const val MAX_BRICKS_TALL = 30f

@Composable
fun LocalMapView(s: GameState, picture: ImageBitmap?, modifier: Modifier = Modifier) {
    // The way the top screen looks, as one angle, eased between the engine's
    // readings so the map turns smoothly instead of stepping.
    val target = if (hypot(s.upX.toFloat(), s.upZ.toFloat()) < 512f) -PI.toFloat() / 2
        else atan2(s.upZ.toFloat(), s.upX.toFloat())
    // Kept unwrapped, so a turn through west or east never spins the long way round.
    val last = remember { floatArrayOf(target) }
    var d = (target - last[0]) % (2 * PI.toFloat())
    if (d > PI) d -= 2 * PI.toFloat()
    if (d < -PI) d += 2 * PI.toFloat()
    last[0] += d
    val angle by animateFloatAsState(last[0], tween(180, easing = LinearEasing), label = "map turn")
    // Which side of up the screen's right is: the world's handedness on screen.
    val hand = if (s.rightX.toLong() * s.upZ - s.rightZ.toLong() * s.upX >= 0) 1f else -1f

    Canvas(modifier.fillMaxSize().clipToBounds()) {
        if (picture == null || !s.mapLive) return@Canvas
        drawMap(s, picture, angle, hand)
    }
}

private fun DrawScope.drawMap(s: GameState, picture: ImageBitmap, angle: Float, hand: Float) {
    // Screen up and right in world terms, square to each other.
    val ux = cos(angle)
    val uz = sin(angle)
    val rx = hand * uz
    val rz = -hand * ux

    // The drawn area, and how big it comes out once turned.
    val x0 = s.mapBound(0) * LocalMap.BRICK
    val z0 = s.mapBound(1) * LocalMap.BRICK
    val x1 = (s.mapBound(2) + 1) * LocalMap.BRICK
    val z1 = (s.mapBound(3) + 1) * LocalMap.BRICK
    val cxw = (x0 + x1) / 2
    val czw = (z0 + z1) / 2
    var spanX = 0f
    var spanY = 0f
    for ((px, pz) in listOf(x0 to z0, x1 to z0, x0 to z1, x1 to z1)) {
        val dx = px - cxw
        val dz = pz - czw
        spanX = max(spanX, abs(dx * rx + dz * rz) * 2)
        spanY = max(spanY, abs(dx * ux + dz * uz) * 2)
    }
    val fit = min(size.width * 0.94f / spanX.coerceAtLeast(1f), size.height * 0.94f / spanY.coerceAtLeast(1f))
    val closest = size.height / (MAX_BRICKS_TALL * LocalMap.BRICK)
    val scale = max(fit, closest)

    // Fitted, the area sits in the middle; closer than that, the hero does.
    val (ox, oz) = if (scale > fit) s.heroX.toFloat() to s.heroZ.toFloat() else cxw to czw

    fun toScreen(wx: Float, wz: Float): Offset {
        val dx = wx - ox
        val dz = wz - oz
        return Offset(size.width / 2 + (dx * rx + dz * rz) * scale, size.height / 2 - (dx * ux + dz * uz) * scale)
    }

    // Picture pixel (u, v) is world origin + (u, v) * 128: one affine map to the screen.
    val k = LocalMap.UNITS_PER_PX * scale
    val origin = toScreen(s.mapOriginX.toFloat(), s.mapOriginZ.toFloat())
    val m = Matrix().apply {
        values[Matrix.ScaleX] = rx * k
        values[Matrix.SkewY] = -ux * k
        values[Matrix.SkewX] = rz * k
        values[Matrix.ScaleY] = -uz * k
        values[Matrix.TranslateX] = origin.x
        values[Matrix.TranslateY] = origin.y
    }
    withTransform({ transform(m) }) {
        drawImage(picture, filterQuality = FilterQuality.None)
    }

    val dot = (size.minDimension / 70f).coerceIn(4f, 9f)
    for (i in 0 until s.actorCount) {
        val (ax, az, kind) = s.actor(i)
        val p = toScreen(ax.toFloat(), az.toFloat())
        if (kind == 2) {
            drawRect(Outline, Offset(p.x - dot, p.y - dot), Size(dot * 2, dot * 2))
            drawRect(PushMark, Offset(p.x - dot + 2, p.y - dot + 2), Size(dot * 2 - 4, dot * 2 - 4))
        } else {
            drawCircle(Outline, dot + 2, p)
            drawCircle(ActorMark, dot, p)
        }
    }

    // The hero: an arrow the way he faces, as the top screen would show it.
    val h = toScreen(s.heroX.toFloat(), s.heroZ.toFloat())
    var fx = s.faceX * rx + s.faceZ * rz
    var fy = -(s.faceX * ux + s.faceZ * uz)
    val len = hypot(fx, fy)
    if (len < 1f) { fx = 0f; fy = -1f } else { fx /= len; fy /= len }
    val r = dot * 2.6f
    val arrow = Path().apply {
        moveTo(h.x + fx * r, h.y + fy * r)
        lineTo(h.x - fx * r * 0.7f - fy * r * 0.75f, h.y - fy * r * 0.7f + fx * r * 0.75f)
        lineTo(h.x - fx * r * 0.3f, h.y - fy * r * 0.3f)
        lineTo(h.x - fx * r * 0.7f + fy * r * 0.75f, h.y - fy * r * 0.7f - fx * r * 0.75f)
        close()
    }
    drawPath(arrow, Outline, style = Stroke(width = 5f))
    drawPath(arrow, HeroGold)
}
