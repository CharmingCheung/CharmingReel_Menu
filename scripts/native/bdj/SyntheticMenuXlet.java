/* Original synthetic BD-J menu; no media, network, storage or volume operations. */
package app.charmingreel.bdj.probe;

import java.awt.Color;
import java.awt.Graphics;
import java.awt.Font;
import java.awt.event.KeyEvent;
import javax.tv.xlet.Xlet;
import javax.tv.xlet.XletContext;
import org.dvb.event.EventManager;
import org.dvb.event.UserEvent;
import org.dvb.event.UserEventListener;
import org.dvb.event.UserEventRepository;
import org.havi.ui.HScene;
import org.havi.ui.HSceneFactory;
import org.havi.ui.HComponent;

public final class SyntheticMenuXlet extends HComponent implements Xlet, UserEventListener {
    private static final long serialVersionUID = 1L;
    private HScene scene;
    private volatile boolean alternate;

    public void initXlet(XletContext context) {
        scene = HSceneFactory.getInstance().getDefaultHScene();
        scene.setLayout(null);
        setBounds(480, 270, 960, 540);
        scene.add(this);
        UserEventRepository keys = new UserEventRepository("synthetic-navigation");
        keys.addAllArrowKeys();
        keys.addKey(KeyEvent.VK_ENTER);
        EventManager.getInstance().addUserEventListener(this, keys);
    }

    public void startXlet() {
        setVisible(true);
        scene.setVisible(true);
        requestFocus();
        repaint();
    }

    public void pauseXlet() {
        scene.setVisible(false);
    }

    public void destroyXlet(boolean unconditional) {
        EventManager.getInstance().removeUserEventListener(this);
        scene.remove(this);
        scene.setVisible(false);
    }

    public void userEventReceived(UserEvent event) {
        if (event.getType() == KeyEvent.KEY_PRESSED) {
            alternate = !alternate;
            repaint(0, 0, 320, 180);
            // Repeated input plus safepoints exercises the host that previously
            // aborted while releasing JIT inline-cache holders.
            if (event.getCode() == KeyEvent.VK_ENTER) System.gc();
        }
    }

    public void paint(Graphics graphics) {
        graphics.setColor(alternate ? Color.GREEN : Color.ORANGE);
        graphics.fillRect(0, 0, 960, 540);
        graphics.setColor(Color.WHITE);
        graphics.setFont(new Font("SansSerif", Font.PLAIN, 32));
        graphics.drawString("Synthetic BD-J menu", 32, 250);
        graphics.drawString("Use direction keys or Confirm", 32, 300);
    }

    public void update(Graphics graphics) {
        paint(graphics);
    }
}
