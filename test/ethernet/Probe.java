package org.chopinlab.ethernetprobe;

import android.app.Instrumentation;
import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.os.Bundle;
import java.io.InputStream;
import java.net.URL;
import java.security.MessageDigest;
import javax.net.ssl.HttpsURLConnection;

public final class Probe extends Instrumentation {
    @Override public void onCreate(Bundle args) { super.onCreate(args); start(); }
    @Override public void onStart() {
        Bundle out = new Bundle();
        try {
            Context ctx = getTargetContext();
            ConnectivityManager cm = ctx.getSystemService(ConnectivityManager.class);
            Network n = cm.getActiveNetwork();
            NetworkCapabilities caps = cm.getNetworkCapabilities(n);
            if (android.os.Process.myUid() < 10000 || caps == null ||
                !caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) ||
                !caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET) ||
                !"eth98".equals(cm.getLinkProperties(n).getInterfaceName()))
                throw new IllegalStateException("Not using default Ethernet");
            out.putString("interface", "eth98");
            out.putBoolean("validated", caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED));
            URL source = new URL("https://dl-cdn.alpinelinux.org/alpine/v3.21/main/aarch64/APKINDEX.tar.gz");
            HttpsURLConnection conn = (HttpsURLConnection)source.openConnection();
            conn.setInstanceFollowRedirects(false);
            conn.setConnectTimeout(10000);
            conn.setReadTimeout(12000);
            conn.setUseCaches(false);
            conn.setRequestProperty("Accept-Encoding", "identity");
            if (conn.getResponseCode() != 200) throw new IllegalStateException("HTTP " + conn.getResponseCode());
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            int bytes = 0;
            try (InputStream in = conn.getInputStream()) {
                byte[] buf = new byte[8192];
                int count;
                while ((count = in.read(buf)) != -1) {
                    bytes += count;
                    if (bytes > 8388608) throw new IllegalStateException("size limit");
                    digest.update(buf,0,count);
                }
            } finally { conn.disconnect(); }
            if (!n.equals(cm.getActiveNetwork()) || bytes < 262144) throw new IllegalStateException("network or size");
            StringBuilder hash = new StringBuilder();
            for (byte b : digest.digest()) hash.append(String.format("%02x",b & 255));
            out.putString("sha256",hash.toString());
            out.putInt("bytes",bytes);
            finish(-1,out);
        } catch (Exception ex) {
            out.putString("error",ex.toString());
            finish(0,out);
        }
    }
}
