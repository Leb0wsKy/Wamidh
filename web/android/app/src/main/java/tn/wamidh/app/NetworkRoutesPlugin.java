package tn.wamidh.app;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.util.Log;

import com.getcapacitor.JSObject;
import com.getcapacitor.Plugin;
import com.getcapacitor.PluginCall;
import com.getcapacitor.PluginMethod;
import com.getcapacitor.annotation.CapacitorPlugin;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

/**
 * Two networks at once. The station ESP32's WiFi (WAMIDH-STATION) has no internet, and while
 * the phone is on it Android sends the app's traffic there: the map tiles never load.
 *
 * - Mobile data is kept up next to the WiFi, and the app's own traffic (the WebView: map tiles)
 *   is bound to it. Without mobile data, nothing is bound and everything uses the WiFi.
 * - Requests to the station go through {@link #request} on the WiFi network explicitly.
 */
@CapacitorPlugin(name = "NetworkRoutes")
public class NetworkRoutesPlugin extends Plugin {

    private static final String TAG = "WamidhNetwork";
    private ConnectivityManager cm;
    private volatile Network wifi;
    private volatile Network cellular;
    private ConnectivityManager.NetworkCallback wifiCallback;
    private ConnectivityManager.NetworkCallback cellularCallback;

    @Override
    public void load() {
        cm = (ConnectivityManager) getContext().getSystemService(Context.CONNECTIVITY_SERVICE);

        // The WiFi network, internet or not (the station's has none).
        wifiCallback = new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                wifi = network;
                Log.i(TAG, "WiFi available");
            }

            @Override
            public void onLost(Network network) {
                if (network.equals(wifi)) wifi = null;
            }
        };
        cm.registerNetworkCallback(
            new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .build(),
            wifiCallback
        );

        // Ask Android to keep mobile data up even though WiFi is connected, and send the app's
        // own traffic (map tiles) over it.
        cellularCallback = new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                cellular = network;
                boolean ok = cm.bindProcessToNetwork(network);
                Log.i(TAG, "mobile data available, map traffic bound to it: " + ok);
            }

            @Override
            public void onLost(Network network) {
                if (network.equals(cellular)) {
                    cellular = null;
                    cm.bindProcessToNetwork(null);
                    Log.i(TAG, "mobile data lost, map traffic back to the default network");
                }
            }
        };
        try {
            cm.requestNetwork(
                new NetworkRequest.Builder()
                    .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                    .build(),
                cellularCallback
            );
        } catch (SecurityException e) {
            Log.w(TAG, "cannot request mobile data: " + e.getMessage());
        }
    }

    @Override
    protected void handleOnDestroy() {
        try {
            cm.unregisterNetworkCallback(wifiCallback);
            cm.unregisterNetworkCallback(cellularCallback);
        } catch (IllegalArgumentException ignored) {
            // already unregistered
        }
        cm.bindProcessToNetwork(null);
    }

    /** HTTP request to the station, on the WiFi network: {url, method, timeoutMs} -> {status, body}. */
    @PluginMethod
    public void request(PluginCall call) {
        String url = call.getString("url");
        String method = call.getString("method", "GET");
        int timeout = call.getInt("timeoutMs", 4000);
        if (url == null) {
            call.reject("url missing");
            return;
        }
        getBridge().execute(() -> {
            HttpURLConnection conn = null;
            try {
                Network via = wifi;
                URL u = new URL(url);
                conn = (HttpURLConnection) (via != null ? via.openConnection(u) : u.openConnection());
                conn.setRequestMethod(method);
                conn.setConnectTimeout(timeout);
                conn.setReadTimeout(timeout);
                conn.setUseCaches(false);
                if ("POST".equals(method)) {
                    conn.setDoOutput(true);
                    try (OutputStream out = conn.getOutputStream()) {
                        out.write(new byte[0]);
                    }
                }
                int status = conn.getResponseCode();
                InputStream in = status >= 400 ? conn.getErrorStream() : conn.getInputStream();
                String body = "";
                if (in != null) {
                    try (InputStream s = in; ByteArrayOutputStream buf = new ByteArrayOutputStream()) {
                        byte[] chunk = new byte[8192];
                        int n;
                        while ((n = s.read(chunk)) > 0) buf.write(chunk, 0, n);
                        body = buf.toString(StandardCharsets.UTF_8.name());
                    }
                }
                JSObject ret = new JSObject();
                ret.put("status", status);
                ret.put("body", body);
                ret.put("wifi", via != null);
                call.resolve(ret);
            } catch (Exception e) {
                call.reject(e.getClass().getSimpleName() + ": " + e.getMessage());
            } finally {
                if (conn != null) conn.disconnect();
            }
        });
    }
}
