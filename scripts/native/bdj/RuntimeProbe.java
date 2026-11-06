/* Original synthetic runtime probe. No real media, network, credentials or playback. */
package app.charmingreel.bdj.probe;

import java.awt.AlphaComposite;
import java.awt.Color;
import java.awt.Graphics2D;
import java.awt.image.BufferedImage;
import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicInteger;

public final class RuntimeProbe {
    private RuntimeProbe() {}

    public static void main(String[] args) throws Exception {
        if (!run()) throw new IllegalStateException("Synthetic runtime probe failed");
    }

    public static boolean run() throws Exception {
        // Actual headless AWT raster operations, including ARGB alpha, rather
        // than merely finding a class that still has missing native symbols.
        BufferedImage image = new BufferedImage(64, 32, BufferedImage.TYPE_INT_ARGB);
        Graphics2D graphics = image.createGraphics();
        try {
            graphics.setComposite(AlphaComposite.Src);
            graphics.setColor(new Color(0x80FF6600, true));
            graphics.fillRect(8, 4, 12, 6);
        } finally {
            graphics.dispose();
        }
        if (image.getRGB(8, 4) != 0x80FF6600 || image.getRGB(0, 0) != 0) return false;
        System.out.println("BDJ_PROBE_AWT_ARGB_OK");
        ByteBuffer buffer = ByteBuffer.allocateDirect(16);
        buffer.putLong(0, 0x1020304050607080L);
        if (buffer.getLong(0) != 0x1020304050607080L) return false;
        AtomicInteger value = new AtomicInteger();
        Thread worker = new Thread(() -> value.set(7), "bdj-synthetic-probe");
        worker.start();
        worker.join(5000);
        if (worker.isAlive() || value.get() != 7) return false;
        System.out.println("BDJ_PROBE_THREAD_DIRECT_BUFFER_OK");
        return true;
    }
}
