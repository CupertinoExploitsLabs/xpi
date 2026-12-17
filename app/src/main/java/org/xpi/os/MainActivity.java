package org.xpi.os;

import android.app.Activity;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetFileDescriptor;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.media.SoundPool;
import android.os.Bundle;
import android.os.Handler;
import android.os.SystemClock;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.Toast;

import java.io.File;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Calendar;

/** Shows XPi on a fixed 800x480 surface and feeds it touches and keys.  Two modes: "emulated" runs the real XPi PC kernel inside
 *  the built-in x86 emulator (xpemu); "native" (the second launcher icon) runs the shared UI code directly. */
public class MainActivity extends Activity implements SurfaceHolder.Callback, View.OnTouchListener {
    static { System.loadLibrary("xpi"); }

    private native int nativeInit(String diskPath, ByteBuffer assets, int todSecs);
    private native int nativeInitEmu(String savePath, ByteBuffer img, int len, int todSecs);
    private native boolean nativeChanged();
    private native String nativeError();
    private native void nativeFlush();
    private native int nativeWidth();
    private native int nativeHeight();
    private native void nativeBootFrame(int n);
    private native void nativeShowDesktop();
    private native void nativeTick(int secs);
    private native void nativePoll();
    private native void nativePointer(int x, int y);
    private native void nativeButton(int down);
    private native void nativeRButton(int down);
    private native void nativeKey(int k);
    private native void nativeWheel(int dz);
    private native boolean nativeIsOff();
    private native void nativeRender(Bitmap bmp);

    private static final int SOUNDS = 14;
    private final Handler handler = new Handler();
    private SurfaceView view;
    private SurfaceHolder holder;
    private Bitmap bmp;
    private SoundPool pool;
    private final int[] soundId = new int[SOUNDS];
    private float volume = 1f;
    private boolean ok, surfaceReady, dirty = true, desktop, off, emu;
    private final ArrayList<AudioTrack> tracks = new ArrayList<AudioTrack>();
    private int bootFrame;
    private long startMs, lastSecond = -1, offAt;

    // touch state: a press only becomes a "left button down" once the finger moves or lifts, so a long press can be a right click
    private boolean pending, longPressed, dragging;
    private float downX, downY;
    private final Runnable longPress = new Runnable() {
        public void run() {
            if (!pending) return;
            pending = false; longPressed = true;
            nativePointer((int) downX, (int) downY);
            nativeRButton(1);
            dirty = true;
        }
    };

    private final Runnable loop = new Runnable() {
        public void run() {
            if (!ok) return;
            long now = SystemClock.elapsedRealtime();
            if (!desktop) {
                nativeBootFrame(bootFrame++);
                dirty = true;
                if (bootFrame >= 40) { desktop = true; nativeShowDesktop(); }
            } else {
                long sec = (now - startMs) / 1000;
                if (sec != lastSecond) { lastSecond = sec; nativeTick((int) sec); dirty = true; }
                nativePoll();
                if (emu) {
                    if (nativeChanged()) dirty = true;
                    String err = nativeError();
                    if (err != null) { fallBackToNative(err); handler.postDelayed(this, 60); return; }
                }
                if (nativeIsOff()) {
                    if (!off) { off = true; offAt = now + 3500; dirty = true; }      // let the shutdown sound finish
                    else if (now >= offAt) { finish(); return; }
                }
            }
            if (dirty && surfaceReady) draw();
            handler.postDelayed(this, desktop ? 25 : 60);
        }
    };

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        view = new SurfaceView(this);
        view.setOnTouchListener(this);
        view.setFocusable(true);
        view.setFocusableInTouchMode(true);
        holder = view.getHolder();
        holder.addCallback(this);
        setContentView(view);
        initSound();
        startMs = SystemClock.elapsedRealtime();
        Calendar c = Calendar.getInstance();
        int tod = c.get(Calendar.HOUR_OF_DAY) * 3600 + c.get(Calendar.MINUTE) * 60 + c.get(Calendar.SECOND);
        boolean wantNative = false;
        try {                                           // the "XPi (native)" icon is an alias that carries this flag
            ActivityInfo ai = getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA);
            wantNative = ai.metaData != null && "native".equals(ai.metaData.getString("xpi.mode"));
        } catch (Exception e) { }
        ok = false;
        if (!wantNative) ok = startEmulated(tod);
        if (!ok) ok = startNative(tod);
        if (ok) {
            bmp = Bitmap.createBitmap(nativeWidth(), nativeHeight(), Bitmap.Config.ARGB_8888);
            holder.setFixedSize(nativeWidth(), nativeHeight());          // the system scales this to the real screen
        }
    }

    private int todNow() {
        Calendar c = Calendar.getInstance();
        return c.get(Calendar.HOUR_OF_DAY) * 3600 + c.get(Calendar.MINUTE) * 60 + c.get(Calendar.SECOND);
    }

    /** Boots the real XPi kernel (assets/xpi.img) in the built-in emulator.  The image is loaded into native-visible memory
     *  and the emulator writes the user's saved files into xpi-save.dat. */
    private boolean startEmulated(int tod) {
        try {
            ByteBuffer bb = ByteBuffer.allocateDirect(10 << 20);
            InputStream in = getAssets().open("xpi.img");
            byte[] chunk = new byte[1 << 16];
            int total = 0, r;
            while ((r = in.read(chunk)) > 0) { bb.put(chunk, 0, r); total += r; }
            in.close();
            File save = new File(getFilesDir(), "xpi-save.dat");
            if (nativeInitEmu(save.getAbsolutePath(), bb, total, tod) != 0) return false;
            emu = true; desktop = true;                  // the emulated kernel draws its own boot screen
            return true;
        } catch (Throwable e) { emu = false; return false; }
    }

    private boolean startNative(int tod) {
        try {
            byte[] a = readAsset("assets.bin");
            ByteBuffer bb = ByteBuffer.allocateDirect(a.length);
            bb.put(a); bb.rewind();
            File disk = new File(getFilesDir(), "xpi.dat");
            emu = false; desktop = false; bootFrame = 0;
            return nativeInit(disk.getAbsolutePath(), bb, tod) == 0;
        } catch (Throwable e) { return false; }
    }

    /** The emulator hit something it cannot run: say so and carry on with the native UI so the phone is still usable. */
    private void fallBackToNative(String why) {
        nativeFlush();
        Toast.makeText(this, "Emulator stopped: " + why + " - switching to native mode", Toast.LENGTH_LONG).show();
        ok = startNative(todNow());
        dirty = true;
    }

    private byte[] readAsset(String name) throws Exception {
        InputStream in = getAssets().open(name);
        byte[] buf = new byte[in.available() > 0 ? in.available() : 1 << 20];
        int n = 0, r;
        while ((r = in.read(buf, n, buf.length - n)) > 0) {
            n += r;
            if (n == buf.length) buf = java.util.Arrays.copyOf(buf, buf.length * 2);
        }
        in.close();
        return java.util.Arrays.copyOf(buf, n);
    }

    // ---- sound (called from the C code through JNI) ----
    private void initSound() {
        pool = new SoundPool(4, AudioManager.STREAM_MUSIC, 0);
        for (int i = 0; i < SOUNDS; i++) {
            try {
                AssetFileDescriptor fd = getAssets().openFd(String.format("sounds/s%02d.wav", i));
                soundId[i] = pool.load(fd, 1);
                fd.close();
            } catch (Exception e) { soundId[i] = 0; }
        }
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
    }
    public void playSound(int id) {
        if (id >= 0 && id < SOUNDS && soundId[id] != 0) pool.play(soundId[id], volume, volume, 1, 0, 1f);
    }
    /** 48 kHz stereo PCM from the emulated sound card (the guest asked for a sound). */
    public void playPcm(short[] data, int rate) {
        try {
            AudioTrack t = new AudioTrack(AudioManager.STREAM_MUSIC, rate, AudioFormat.CHANNEL_OUT_STEREO,
                    AudioFormat.ENCODING_PCM_16BIT, data.length * 2, AudioTrack.MODE_STATIC);
            if (t.getState() != AudioTrack.STATE_INITIALIZED) { t.release(); return; }
            t.write(data, 0, data.length);
            t.play();
            tracks.add(t);
            while (tracks.size() > 4) { AudioTrack o = tracks.remove(0); try { o.stop(); } catch (Exception e) { } o.release(); }
        } catch (Throwable e) { }
    }
    public void setSoundVolume(int level) { volume = (8 - Math.max(0, Math.min(7, level))) / 8f; }

    // ---- drawing ----
    private void draw() {
        Canvas c = holder.lockCanvas();
        if (c == null) return;
        nativeRender(bmp);
        c.drawBitmap(bmp, 0, 0, null);
        holder.unlockCanvasAndPost(c);
        dirty = false;
    }
    public void surfaceCreated(SurfaceHolder h) { surfaceReady = true; dirty = true; handler.removeCallbacks(loop); handler.post(loop); }
    public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { dirty = true; }
    public void surfaceDestroyed(SurfaceHolder h) { surfaceReady = false; }
    @Override protected void onPause() { super.onPause(); handler.removeCallbacks(loop); if (ok) nativeFlush(); }
    @Override protected void onResume() { super.onResume(); if (ok && surfaceReady) { handler.removeCallbacks(loop); handler.post(loop); } }
    @Override protected void onDestroy() {
        super.onDestroy();
        if (ok) nativeFlush();
        if (pool != null) pool.release();
        for (AudioTrack t : tracks) { try { t.release(); } catch (Exception e) { } }
    }

    // ---- touch ----
    public boolean onTouch(View v, MotionEvent e) {
        if (!ok || !desktop) return true;
        int w = Math.max(1, v.getWidth()), h = Math.max(1, v.getHeight());
        float x = e.getX() * nativeWidth() / w, y = e.getY() * nativeHeight() / h;
        switch (e.getActionMasked()) {
        case MotionEvent.ACTION_DOWN:
            downX = x; downY = y; pending = true; longPressed = false; dragging = false;
            nativePointer((int) x, (int) y);
            handler.postDelayed(longPress, 550);
            break;
        case MotionEvent.ACTION_MOVE:
            if (pending && Math.abs(x - downX) + Math.abs(y - downY) > 10) {   // the finger really moves: start dragging from where it went down
                pending = false; dragging = true;
                handler.removeCallbacks(longPress);
                nativePointer((int) downX, (int) downY);
                nativeButton(1);
            }
            nativePointer((int) x, (int) y);
            break;
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_CANCEL:
            handler.removeCallbacks(longPress);
            nativePointer((int) x, (int) y);
            if (pending) { nativePointer((int) downX, (int) downY); nativeButton(1); nativeButton(0); }   // a plain tap = click
            else if (longPressed) nativeRButton(0);
            else if (dragging) nativeButton(0);
            pending = longPressed = dragging = false;
            break;
        }
        dirty = true;
        return true;
    }

    // ---- keys (hardware keyboard or Back/Menu) ----
    @Override public boolean onKeyDown(int code, KeyEvent e) {
        if (!ok || !desktop) return super.onKeyDown(code, e);
        int k = 0;
        switch (code) {
        case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_MENU: k = 0x1B; break;       // opens / closes Start
        case KeyEvent.KEYCODE_ENTER: k = 0x0D; break;
        case KeyEvent.KEYCODE_TAB: k = 0x09; break;
        case KeyEvent.KEYCODE_DEL: k = 0x08; break;
        case KeyEvent.KEYCODE_FORWARD_DEL: k = 0x109; break;                       // KEY_DELETE
        case KeyEvent.KEYCODE_DPAD_UP: k = 0x101; break;
        case KeyEvent.KEYCODE_DPAD_DOWN: k = 0x102; break;
        case KeyEvent.KEYCODE_DPAD_LEFT: k = 0x103; break;
        case KeyEvent.KEYCODE_DPAD_RIGHT: k = 0x104; break;
        case KeyEvent.KEYCODE_MOVE_HOME: k = 0x10A; break;
        case KeyEvent.KEYCODE_MOVE_END: k = 0x10B; break;
        case KeyEvent.KEYCODE_PAGE_UP: k = 0x10C; break;
        case KeyEvent.KEYCODE_PAGE_DOWN: k = 0x10D; break;
        default: {
            int u = e.getUnicodeChar();
            if (u >= 32 && u < 127) k = e.isCtrlPressed() && Character.isLetter(u) ? (u & 0x1F) : u;
        }
        }
        if (k == 0) return super.onKeyDown(code, e);
        nativeKey(k);
        dirty = true;
        return true;
    }
}
