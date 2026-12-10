package org.s5iiunlock.lightbulb;

import android.app.PendingIntent;
import android.content.ContentResolver;
import android.content.ContentUris;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.MediaStore;
import android.system.Os;
import android.system.StructStatVfs;
import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.util.ArrayList;
import org.libsdl.app.SDLActivity;

/** SDL's activity plus the Android-only parts: USB permission and SD card documents. */
public class MainActivity extends SDLActivity {
    private static final int PICK_CARD = 0x4C42;
    private static MainActivity self;

    private static native void nativeInit();
    private static native void nativeCardPicked(String treeUri);
    private static native void nativeLog(int level, String msg);

    private static final java.util.LinkedHashSet<String> sessionTrees = new java.util.LinkedHashSet<>();
    private static volatile String unreadableRemovable = "";
    private static volatile String lastVolSummary = "";

    private static void logNative(int level, String msg) {
        try { nativeLog(level, msg); } catch (Throwable ignored) {}
    }

    @Override protected String[] getLibraries() { return new String[] {"SDL3", "main"}; }

    @Override protected void onCreate(Bundle b) {
        self = this;
        super.onCreate(b);
        fastestDisplayMode();
        if (!mBrokenLibraries) nativeInit();
    }

    @Override protected void onResume() {
        self = this;
        super.onResume();
    }

    /** Android may otherwise keep the app at 60 Hz on a 120 Hz screen. */
    private void fastestDisplayMode() {
        android.view.Display d = getWindowManager().getDefaultDisplay();
        android.view.Display.Mode best = d.getMode();
        for (android.view.Display.Mode m : d.getSupportedModes())
            if (m.getPhysicalWidth() == best.getPhysicalWidth() && m.getPhysicalHeight() == best.getPhysicalHeight()
                    && m.getRefreshRate() > best.getRefreshRate()) best = m;
        android.view.WindowManager.LayoutParams p = getWindow().getAttributes();
        p.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(p);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        System.exit(0);  // native state must not survive into the next start
    }

    // -------------------------------------------------------------- updates
    /** "" when done, otherwise what went wrong. */
    public static String download(String url, String file, long max) {
        if (!url.startsWith("https://")) return "Not a secure address.";
        java.net.HttpURLConnection c = null;
        try {
            c = (java.net.HttpURLConnection) new java.net.URL(url).openConnection();  // follows https redirects only
            c.setConnectTimeout(10000);
            c.setReadTimeout(15000);
            c.setRequestProperty("User-Agent", "lightbulb-studio");
            int code = c.getResponseCode();
            if (code == 404) return "Nothing to download there yet.";
            if (code != 200) return "GitHub answered with error " + code + ".";
            try (java.io.InputStream in = c.getInputStream(); FileOutputStream out = new FileOutputStream(file)) {
                byte[] buf = new byte[65536];
                long total = 0;
                int n;
                while ((n = in.read(buf)) > 0) {
                    if ((total += n) > max) return "The download has the wrong size.";
                    out.write(buf, 0, n);
                }
            }
            return "";
        } catch (Exception e) {
            return "No connection to GitHub.";
        } finally {
            if (c != null) c.disconnect();
        }
    }

    private static android.content.BroadcastReceiver installResult;

    /** Hands the file to Android, which asks the user. It must be signed with the same key as this app. */
    public static String installApk(String file) {
        try {
            android.content.pm.PackageInstaller pi = self.getPackageManager().getPackageInstaller();
            android.content.pm.PackageInstaller.SessionParams p = new android.content.pm.PackageInstaller.SessionParams(
                    android.content.pm.PackageInstaller.SessionParams.MODE_FULL_INSTALL);
            p.setAppPackageName(self.getPackageName());
            String action = self.getPackageName() + ".INSTALL";
            if (installResult == null) {
                installResult = new android.content.BroadcastReceiver() {
                    @Override public void onReceive(Context ctx, Intent i) {
                        int s = i.getIntExtra(android.content.pm.PackageInstaller.EXTRA_STATUS, -1);
                        if (s == android.content.pm.PackageInstaller.STATUS_PENDING_USER_ACTION) {
                            Intent ask = (Intent) i.getParcelableExtra(Intent.EXTRA_INTENT);
                            if (ask != null) self.startActivity(ask);
                        } else if (s != android.content.pm.PackageInstaller.STATUS_SUCCESS
                                && s != android.content.pm.PackageInstaller.STATUS_FAILURE_ABORTED) {
                            String m = i.getStringExtra(android.content.pm.PackageInstaller.EXTRA_STATUS_MESSAGE);
                            android.widget.Toast.makeText(self, "Update not installed: " + m, android.widget.Toast.LENGTH_LONG).show();
                        }
                    }
                };
                android.content.IntentFilter f = new android.content.IntentFilter(action);
                if (Build.VERSION.SDK_INT >= 33) self.registerReceiver(installResult, f, Context.RECEIVER_NOT_EXPORTED);
                else self.registerReceiver(installResult, f);
            }
            int id = pi.createSession(p);
            try (android.content.pm.PackageInstaller.Session s = pi.openSession(id)) {
                try (FileInputStream in = new FileInputStream(file);
                     java.io.OutputStream out = s.openWrite("app", 0, new java.io.File(file).length())) {
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    s.fsync(out);
                }
                Intent i = new Intent(action).setPackage(self.getPackageName());
                int flags = Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT
                                                        : PendingIntent.FLAG_UPDATE_CURRENT;
                s.commit(PendingIntent.getBroadcast(self, id, i, flags).getIntentSender());
            }
            return "";
        } catch (Exception e) {
            return "Android could not start the installation: " + e.getMessage();
        }
    }

    // ------------------------------------------------------------------ USB
    private static UsbDeviceConnection conn;
    private static String askedFor = "";

    /** File descriptor, or -1 not plugged in, -2 waiting for permission, -3 could not open. */
    public static synchronized int usbOpen() {
        UsbManager m = (UsbManager) self.getSystemService(Context.USB_SERVICE);
        if (m == null) return -1;
        UsbDevice cam = null;
        for (UsbDevice d : m.getDeviceList().values())
            if (d.getVendorId() == 0x04DA && d.getProductId() == 0x2370) cam = d;
        if (cam == null) { askedFor = ""; return -1; }
        if (!m.hasPermission(cam)) {
            if (!askedFor.equals(cam.getDeviceName())) {
                askedFor = cam.getDeviceName();
                Intent i = new Intent("org.s5iiunlock.lightbulb.USB").setPackage(self.getPackageName());
                m.requestPermission(cam, PendingIntent.getBroadcast(self, 0, i, PendingIntent.FLAG_MUTABLE));
            }
            return -2;
        }
        usbClose();
        conn = m.openDevice(cam);
        return conn == null ? -3 : conn.getFileDescriptor();
    }

    public static synchronized void usbClose() {
        if (conn != null) conn.close();
        conn = null;
    }

    public static synchronized void usbAskAgain() { askedFor = ""; }

    // -------------------------------------------------------------- SD card
    public static void pickCard() {
        self.runOnUiThread(() -> {
            Intent i = null;
            if (Build.VERSION.SDK_INT >= 29) {
                try {
                    StorageManager sm = (StorageManager) self.getSystemService(Context.STORAGE_SERVICE);
                    if (sm != null) {
                        ArrayList<StorageVolume> mounted = new ArrayList<>();
                        for (StorageVolume v : sm.getStorageVolumes()) {
                            if (v.isPrimary() || !v.isRemovable()) continue;
                            String st = v.getState();
                            if (Environment.MEDIA_MOUNTED.equals(st) || Environment.MEDIA_MOUNTED_READ_ONLY.equals(st)) {
                                mounted.add(v);
                            }
                        }
                        if (mounted.size() == 1) {
                            StorageVolume v = mounted.get(0);
                            i = v.createOpenDocumentTreeIntent();
                            // Android 11+ will not hand out the card's top folder; start in DATA,
                            // where the camera keeps its clips, so "Use this folder" just works.
                            if (Build.VERSION.SDK_INT >= 30 && v.getUuid() != null) {
                                i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(
                                        "com.android.externalstorage.documents", v.getUuid() + ":DATA"));
                            }
                            logNative(0, "Android picker: opening directly on removable volume " + v.getDescription(self));
                        }
                    }
                } catch (Exception e) {
                    i = null;
                }
            }
            if (i == null) {
                i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            }
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                    | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
            i.putExtra("android.provider.extra.SHOW_ADVANCED", true);
            i.putExtra("android.content.extra.SHOW_ADVANCED", true);
            try {
                self.startActivityForResult(i, PICK_CARD);
            } catch (Exception e) {
                logNative(2, "Android folder picker failed to start: " + e.getMessage());
            }
        });
    }

    @Override protected void onActivityResult(int code, int result, Intent data) {
        if (code == PICK_CARD) {
            if (result == RESULT_OK && data != null && data.getData() != null) {
                Uri u = data.getData();
                int takeFlags = data.getFlags()
                        & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                if (takeFlags == 0) {
                    takeFlags = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
                }
                boolean persisted = false;
                try {
                    getContentResolver().takePersistableUriPermission(u, takeFlags);
                    persisted = true;
                } catch (SecurityException e) {
                    try {
                        getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                        persisted = true;
                    } catch (SecurityException ignored) { /* kept in sessionTrees until app closes */ }
                }
                synchronized (sessionTrees) {
                    sessionTrees.add(u.toString());
                }
                logNative(0, "Android card picked: " + u.toString() + (persisted ? " (persisted)" : " (session only)"));
                nativeCardPicked(u.toString());
            } else {
                logNative(1, "Android card picker returned result=" + result + (data == null ? " (no data)" : ""));
            }
            return;
        }
        super.onActivityResult(code, result, data);
    }

    /** 0 not needed on this Android version, 1 allowed, 2 not allowed yet */
    public static int allFiles() {
        if (Build.VERSION.SDK_INT < 30) return 0;
        return Environment.isExternalStorageManager() ? 1 : 2;
    }

    public static void askAllFiles() {
        if (Build.VERSION.SDK_INT < 30) return;
        self.runOnUiThread(() -> {
            try {
                self.startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + self.getPackageName())));
            } catch (Exception e) {
                self.startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        });
    }

    private static String toHex(String s) {
        byte[] b = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        StringBuilder sb = new StringBuilder(b.length * 2);
        final char[] d = "0123456789abcdef".toCharArray();
        for (byte x : b) { sb.append(d[(x >> 4) & 0xF]); sb.append(d[x & 0xF]); }
        return sb.toString();
    }

    private static boolean isReadableDir(java.io.File d) {
        if (d == null) return false;
        try {
            return d.isDirectory() && d.canRead() && d.listFiles() != null;
        } catch (Exception e) {
            return false;
        }
    }

    public static String unreadableVolume() {
        return unreadableRemovable;
    }

    /** path \t name \t read-only (0/1) for every removable card (POSIX + persisted/session SAF trees) */
    public static String[] volumes() {
        ArrayList<String> out = new ArrayList<>();
        java.util.HashSet<String> seen = new java.util.HashSet<>();
        String detectedUnreadable = "";
        StringBuilder diag = new StringBuilder();
        int af = allFiles();
        StorageManager sm = (StorageManager) self.getSystemService(Context.STORAGE_SERVICE);
        if (sm != null) {
            for (StorageVolume v : sm.getStorageVolumes()) {
                if (v.isPrimary() || !v.isRemovable()) continue;
                boolean ro = Environment.MEDIA_MOUNTED_READ_ONLY.equals(v.getState());
                if (!ro && !Environment.MEDIA_MOUNTED.equals(v.getState())) continue;
                String desc = v.getDescription(self);
                if (desc == null || desc.isEmpty()) desc = "SD card";
                java.io.File chosen = null;
                if (af != 2) {
                    java.io.File d1 = (Build.VERSION.SDK_INT >= 30) ? v.getDirectory() : null;
                    if (isReadableDir(d1)) chosen = d1;
                    if (chosen == null && v.getUuid() != null && !v.getUuid().isEmpty()) {
                        java.io.File d2 = new java.io.File("/storage/" + v.getUuid());
                        if (isReadableDir(d2)) chosen = d2;
                        if (chosen == null) {
                            java.io.File d3 = new java.io.File("/mnt/media_rw/" + v.getUuid());
                            if (isReadableDir(d3)) chosen = d3;
                        }
                    }
                }
                if (chosen != null) {
                    String p = chosen.getPath();
                    boolean effRo = ro || !chosen.canWrite();
                    if (seen.add(p)) out.add(p + "\t" + desc + "\t" + (effRo ? 1 : 0) + "\t0");
                    if (v.getUuid() != null) seen.add("uuid:" + v.getUuid());
                    diag.append("posix:").append(p).append(' ');
                } else {
                    if (detectedUnreadable.isEmpty()) detectedUnreadable = desc;
                    diag.append("blocked:").append(desc).append("(uuid=").append(v.getUuid()).append(") ");
                }
            }
        }
        if (af != 2) {
            // Derive removable /storage/<UUID> roots via getExternalFilesDirs() (works even when /storage is 0711)
            try {
                java.io.File[] extDirs = self.getExternalFilesDirs(null);
                if (extDirs != null) {
                    for (int idx = 1; idx < extDirs.length; ++idx) {
                        java.io.File ef = extDirs[idx];
                        if (ef == null) continue;
                        String ep = ef.getPath();
                        int cut = ep.indexOf("/Android/");
                        if (cut <= 0) continue;
                        java.io.File root = new java.io.File(ep.substring(0, cut));
                        if (isReadableDir(root)) {
                            String p = root.getPath();
                            if (seen.add(p)) {
                                seen.add("uuid:" + root.getName());
                                out.add(p + "\tSD card (" + root.getName() + ")\t" + (root.canWrite() ? 0 : 1) + "\t0");
                                diag.append("ext:").append(p).append(' ');
                            }
                        }
                    }
                }
            } catch (Exception ignored) {}
            // Fallback scan of /storage/* on devices where /storage is listable
            java.io.File storage = new java.io.File("/storage");
            java.io.File[] kids = storage.listFiles();
            if (kids != null) {
                for (java.io.File f : kids) {
                    String n = f.getName();
                    if (n.equals("emulated") || n.equals("self") || !isReadableDir(f)) continue;
                    String p = f.getPath();
                    if (seen.add(p)) {
                        seen.add("uuid:" + n);
                        out.add(p + "\tSD card (" + n + ")\t" + (f.canWrite() ? 0 : 1) + "\t0");
                        diag.append("scan:").append(p).append(' ');
                    }
                }
            }
        }
        // Include persisted SAF tree permissions AND current-session picked trees
        java.util.LinkedHashMap<String, Boolean> safTrees = new java.util.LinkedHashMap<>();
        try {
            for (android.content.UriPermission perm : cr().getPersistedUriPermissions()) {
                if (!perm.isReadPermission()) continue;
                Uri u = perm.getUri();
                if (u == null || !DocumentsContract.isTreeUri(u)) continue;
                safTrees.put(u.toString(), perm.isWritePermission());
            }
        } catch (Exception ignored) {}
        synchronized (sessionTrees) {
            for (String t : sessionTrees) {
                if (!safTrees.containsKey(t)) safTrees.put(t, Boolean.TRUE);
            }
        }
        for (java.util.Map.Entry<String, Boolean> ent : safTrees.entrySet()) {
            String t = ent.getKey();
            // "<uuid>:" is the card's top folder, "<uuid>:DATA" a folder in it
            String docId = "";
            try { docId = rootId(Uri.parse(t)); } catch (Exception ignored) {}
            int colon = docId.indexOf(':');
            String uuid = colon > 0 ? docId.substring(0, colon) : docId;
            boolean sub = colon >= 0 && colon + 1 < docId.length();
            if (!uuid.isEmpty() && seen.contains("uuid:" + uuid)) continue;  // the whole card is open already
            if (cardStat(t, "")[0] != 2) continue;
            String safPath = "/saf/" + toHex(t);
            if (seen.add(safPath)) {
                out.add(safPath + "\t" + cardLabel(t) + "\t" + (ent.getValue() ? 0 : 1) + "\t" + (sub ? 1 : 0));
                diag.append("saf:").append(cardLabel(t)).append(' ');
            }
        }
        unreadableRemovable = out.isEmpty() ? detectedUnreadable : "";
        String summary = "af=" + af + " count=" + out.size() + " " + diag.toString().trim();
        if (!summary.equals(lastVolSummary)) {
            lastVolSummary = summary;
            logNative(0, "Android volumes: " + summary);
        }
        return out.toArray(new String[0]);
    }

    public static void openStorageSettings() {
        self.runOnUiThread(() -> {
            try { self.startActivity(new Intent(android.provider.Settings.ACTION_INTERNAL_STORAGE_SETTINGS)); }
            catch (Exception e) { self.startActivity(new Intent(android.provider.Settings.ACTION_SETTINGS)); }
        });
    }

    private static ContentResolver cr() { return self.getContentResolver(); }

    private static String rootId(Uri tree) { return DocumentsContract.getTreeDocumentId(tree); }

    /** Document id of tree + relative path, or null. Looks names up step by step (any provider). */
    private static String find(Uri tree, String rel) {
        String id = rootId(tree);
        for (String part : rel.split("/")) {
            if (part.isEmpty()) continue;
            id = child(tree, id, part);
            if (id == null) return null;
        }
        return id;
    }

    private static String child(Uri tree, String parent, String name) {
        Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = cr().query(kids, new String[] {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            while (c != null && c.moveToNext())
                if (name.equalsIgnoreCase(c.getString(1))) return c.getString(0);
        }
        return null;
    }

    private static Uri doc(Uri tree, String id) { return DocumentsContract.buildDocumentUriUsingTree(tree, id); }

    /** {kind (0 none, 1 file, 2 folder), size, time} */
    public static long[] cardStat(String t, String rel) {
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return new long[] {0, 0, 0};
            boolean isRoot = (rel == null || rel.isEmpty());
            try (Cursor c = cr().query(doc(tree, id),
                    new String[] {Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED}, null, null, null)) {
                if (c != null && c.moveToFirst()) {
                    String mime = c.isNull(0) ? "" : c.getString(0);
                    long sz = c.isNull(1) ? 0L : c.getLong(1);
                    long mt = c.isNull(2) ? 0L : c.getLong(2);
                    boolean isDir = Document.MIME_TYPE_DIR.equals(mime) || isRoot;
                    return new long[] {isDir ? 2 : 1, sz, mt};
                }
            } catch (Exception ignored) {}
            // Many Android 13-15 ExternalStorageProvider roots refuse doc(tree, rootId) queries
            // or omit MIME_TYPE_DIR; verify the tree root is readable by opening its child cursor!
            if (isRoot) {
                Uri kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
                try (Cursor c = cr().query(kids, new String[] {Document.COLUMN_DOCUMENT_ID}, null, null, null)) {
                    if (c != null) return new long[] {2, 0, 0};
                }
            }
            return new long[] {0, 0, 0};
        } catch (Exception e) { return new long[] {0, 0, 0}; }
    }

    public static byte[] cardRead(String t, String rel, long max) {
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return null;
            try (ParcelFileDescriptor fd = cr().openFileDescriptor(doc(tree, id), "r");
                 FileInputStream in = new FileInputStream(fd.getFileDescriptor())) {
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                byte[] buf = new byte[65536];
                int n;
                while (out.size() < max && (n = in.read(buf, 0, (int) Math.min(buf.length, max - out.size()))) > 0) out.write(buf, 0, n);
                return out.toByteArray();
            }
        } catch (Exception e) { return null; }
    }

    /** A read-only file descriptor the caller owns (RAW clips are read in place), or -1. */
    public static int cardOpenFd(String t, String rel) {
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return -1;
            ParcelFileDescriptor fd = cr().openFileDescriptor(doc(tree, id), "r");
            return fd == null ? -1 : fd.detachFd();
        } catch (Exception e) { return -1; }
    }

    /** A read-only file descriptor for a direct content:// URI (e.g. Open .BIN...), or -1. */
    public static int openContentFd(String uri) {
        try {
            ParcelFileDescriptor fd = cr().openFileDescriptor(Uri.parse(uri), "r");
            return fd == null ? -1 : fd.detachFd();
        } catch (Exception e) { return -1; }
    }

    /** "" when done, otherwise what went wrong. */
    public static String cardWrite(String t, String rel, byte[] data) {
        try {
            Uri tree = Uri.parse(t);
            int slash = rel.lastIndexOf('/');
            String name = rel.substring(slash + 1), dir = rootId(tree);
            for (String part : (slash < 0 ? "" : rel.substring(0, slash)).split("/")) {
                if (part.isEmpty()) continue;
                String next = child(tree, dir, part);
                if (next == null) {
                    Uri made = DocumentsContract.createDocument(cr(), doc(tree, dir), Document.MIME_TYPE_DIR, part);
                    if (made == null) return "could not create the folder " + part;
                    next = DocumentsContract.getDocumentId(made);
                }
                dir = next;
            }
            String id = child(tree, dir, name);
            if (id == null) {
                String mime = name.toUpperCase().endsWith(".TXT") ? "text/plain" : "application/octet-stream";
                Uri made = DocumentsContract.createDocument(cr(), doc(tree, dir), mime, name);
                if (made == null) return "could not create " + name;
                id = DocumentsContract.getDocumentId(made);
                String real = nameOf(tree, id);
                if (!name.equalsIgnoreCase(real)) {
                    DocumentsContract.deleteDocument(cr(), doc(tree, id));
                    return "the system named the file " + real + " instead of " + name;
                }
            }
            try (ParcelFileDescriptor fd = cr().openFileDescriptor(doc(tree, id), "rwt");
                 FileOutputStream out = new FileOutputStream(fd.getFileDescriptor())) {
                out.write(data);
                out.flush();
                fd.getFileDescriptor().sync();
            }
            return "";
        } catch (Exception e) { return String.valueOf(e.getMessage()); }
    }

    private static String nameOf(Uri tree, String id) {
        try (Cursor c = cr().query(doc(tree, id), new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            return c != null && c.moveToFirst() ? c.getString(0) : "";
        }
    }

    public static String cardRemove(String t, String rel) {
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return "not found";
            return DocumentsContract.deleteDocument(cr(), doc(tree, id)) ? "" : "could not delete";
        } catch (Exception e) { return String.valueOf(e.getMessage()); }
    }

    public static String cardRename(String t, String rel, String name) {
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return "not found";
            return DocumentsContract.renameDocument(cr(), doc(tree, id), name) != null ? "" : "could not rename";
        } catch (Exception e) { return String.valueOf(e.getMessage()); }
    }

    /** name \t kind \t size \t time per entry */
    public static String[] cardList(String t, String rel) {
        ArrayList<String> out = new ArrayList<>();
        try {
            Uri tree = Uri.parse(t);
            String id = find(tree, rel);
            if (id == null) return new String[0];
            try (Cursor c = cr().query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id),
                    new String[] {Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED},
                    null, null, null)) {
                while (c != null && c.moveToNext()) {
                    if (c.isNull(0)) continue;
                    String nm = c.getString(0);
                    String mime = c.isNull(1) ? "" : c.getString(1);
                    long sz = c.isNull(2) ? 0L : c.getLong(2);
                    long mt = c.isNull(3) ? 0L : c.getLong(3);
                    out.add(nm + "\t" + (Document.MIME_TYPE_DIR.equals(mime) ? 2 : 1) + "\t" + sz + "\t" + mt);
                }
            }
        } catch (Exception e) { /* card gone */ }
        return out.toArray(new String[0]);
    }

    /** {free, total}, or null when the provider does not say. */
    public static long[] cardSpace(String t) {
        try {
            Uri tree = Uri.parse(t);
            try (ParcelFileDescriptor fd = cr().openFileDescriptor(doc(tree, rootId(tree)), "r")) {
                StructStatVfs s = Os.fstatvfs(fd.getFileDescriptor());
                return new long[] {s.f_bavail * s.f_frsize, s.f_blocks * s.f_frsize};
            }
        } catch (Exception e) { return null; }
    }

    // ------------------------------------------------------------ Downloads
    /** Where the last downloadsOpenFd went, e.g. "Download/Lightbulb/BULB.TXT". */
    private static volatile String lastDownload = "";
    public static String lastDownload() { return lastDownload; }

    /**
     * A write-only descriptor for Download/<sub>/<name> (the caller owns it), or -1. Our own earlier
     * copy is overwritten; Android renames the file if another app's file has that name.
     * Works without any permission on Android 10+, so files reach the card through a file manager
     * even where the card itself cannot be opened.
     */
    public static int downloadsOpenFd(String sub, String name) {
        try {
            if (Build.VERSION.SDK_INT >= 29) {
                ContentResolver r = cr();
                Uri coll = MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY);
                String rel = Environment.DIRECTORY_DOWNLOADS + "/" + sub + "/";
                try (Cursor c = r.query(coll, new String[] {MediaStore.MediaColumns._ID},
                        MediaStore.MediaColumns.RELATIVE_PATH + "=? AND " + MediaStore.MediaColumns.DISPLAY_NAME + "=?",
                        new String[] {rel, name}, null)) {
                    if (c != null && c.moveToFirst()) {
                        ParcelFileDescriptor fd = r.openFileDescriptor(ContentUris.withAppendedId(coll, c.getLong(0)), "wt");
                        if (fd != null) { lastDownload = rel + name; return fd.detachFd(); }
                    }
                }
                ContentValues cv = new ContentValues();
                cv.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
                cv.put(MediaStore.MediaColumns.MIME_TYPE, "application/octet-stream");  // keeps the name, stays out of the gallery
                cv.put(MediaStore.MediaColumns.RELATIVE_PATH, rel);
                Uri u = r.insert(coll, cv);
                if (u == null) return -1;
                String real = name;
                try (Cursor c = r.query(u, new String[] {MediaStore.MediaColumns.DISPLAY_NAME}, null, null, null)) {
                    if (c != null && c.moveToFirst() && !c.isNull(0)) real = c.getString(0);
                }
                ParcelFileDescriptor fd = r.openFileDescriptor(u, "wt");
                if (fd == null) return -1;
                lastDownload = rel + real;
                return fd.detachFd();
            }
            if (self.checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE)
                    != android.content.pm.PackageManager.PERMISSION_GRANTED) {
                self.runOnUiThread(() -> self.requestPermissions(
                        new String[] {android.Manifest.permission.WRITE_EXTERNAL_STORAGE}, 0x4C43));
                return -1;
            }
            java.io.File dir = new java.io.File(
                    Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS), sub);
            if (!dir.isDirectory() && !dir.mkdirs()) return -1;
            java.io.File f = new java.io.File(dir, name);
            ParcelFileDescriptor fd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_WRITE_ONLY
                    | ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_TRUNCATE);
            lastDownload = Environment.DIRECTORY_DOWNLOADS + "/" + sub + "/" + name;
            return fd.detachFd();
        } catch (Exception e) {
            logNative(2, "Saving " + name + " to Downloads failed: " + e.getMessage());
            return -1;
        }
    }

    public static String cardLabel(String t) {
        try {
            Uri tree = Uri.parse(t);
            String rid = rootId(tree);
            String n = nameOf(tree, rid);
            if (n != null && !n.isEmpty() && !n.equalsIgnoreCase("primary")) return n;
            if (rid != null && !rid.isEmpty()) {
                String clean = rid.endsWith(":") ? rid.substring(0, rid.length() - 1) : rid;
                if (!clean.isEmpty()) return "SD card (" + clean + ")";
            }
            return "SD card";
        } catch (Exception e) { return "SD card"; }
    }
}
