package tn.wamidh.app;

import android.Manifest;
import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.telephony.SmsManager;
import android.util.Log;

import androidx.core.content.ContextCompat;

import com.getcapacitor.JSArray;
import com.getcapacitor.JSObject;
import com.getcapacitor.PermissionState;
import com.getcapacitor.Plugin;
import com.getcapacitor.PluginCall;
import com.getcapacitor.PluginMethod;
import com.getcapacitor.annotation.CapacitorPlugin;
import com.getcapacitor.annotation.Permission;
import com.getcapacitor.annotation.PermissionCallback;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Real SMS from the phone's SIM, when the dispatcher confirms the resident alert (Habitants tab).
 * Long Arabic messages are split by Android and rejoined on the receiving phone. Each message
 * reports "sent" (all parts left the phone), "delivered" (the network confirmed reception) or
 * "failed", as "sms" events for the incident log.
 */
@CapacitorPlugin(
    name = "SmsSender",
    permissions = { @Permission(strings = { Manifest.permission.SEND_SMS }, alias = "sms") }
)
public class SmsSenderPlugin extends Plugin {

    private static final String TAG = "WamidhSms";
    private static final String ACTION_SENT = "tn.wamidh.app.SMS_SENT";
    private static final String ACTION_DELIVERED = "tn.wamidh.app.SMS_DELIVERED";
    private static final AtomicInteger NEXT = new AtomicInteger(1);

    /** Parts still awaited per message, for "sent" and "delivered". */
    private final Map<String, int[]> pending = new HashMap<>();
    private final Map<String, Boolean> failed = new HashMap<>();
    private BroadcastReceiver receiver;

    @Override
    public void load() {
        receiver = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                String key = intent.getStringExtra("key");
                String to = intent.getStringExtra("to");
                if (key == null) return;
                boolean sent = ACTION_SENT.equals(intent.getAction());
                synchronized (pending) {
                    int[] left = pending.get(key);
                    if (left == null) return;
                    if (sent && getResultCode() != Activity.RESULT_OK) {
                        if (!Boolean.TRUE.equals(failed.put(key, true))) {
                            report(key, to, "failed", "code " + getResultCode());
                        }
                        return;
                    }
                    int i = sent ? 0 : 1;
                    left[i] -= 1;
                    if (left[i] == 0 && !Boolean.TRUE.equals(failed.get(key))) {
                        report(key, to, sent ? "sent" : "delivered", null);
                    }
                }
            }
        };
        IntentFilter filter = new IntentFilter();
        filter.addAction(ACTION_SENT);
        filter.addAction(ACTION_DELIVERED);
        // Only this app's own PendingIntents come back here.
        ContextCompat.registerReceiver(getContext(), receiver, filter, ContextCompat.RECEIVER_NOT_EXPORTED);
    }

    @Override
    protected void handleOnDestroy() {
        try {
            getContext().unregisterReceiver(receiver);
        } catch (IllegalArgumentException ignored) {
            // not registered
        }
    }

    private void report(String key, String to, String status, String error) {
        JSObject e = new JSObject();
        e.put("key", key);
        e.put("to", to);
        e.put("status", status);
        if (error != null) e.put("error", error);
        Log.i(TAG, "SMS " + key + ": " + status + (error != null ? " (" + error + ")" : ""));
        notifyListeners("sms", e);
    }

    /** {to: string[], text} -> {messages: [{key, to, parts}]}; status follows as "sms" events. */
    @PluginMethod
    public void send(PluginCall call) {
        if (getPermissionState("sms") != PermissionState.GRANTED) {
            requestPermissionForAlias("sms", call, "afterPermission");
            return;
        }
        doSend(call);
    }

    @PermissionCallback
    private void afterPermission(PluginCall call) {
        if (getPermissionState("sms") == PermissionState.GRANTED) doSend(call);
        else call.reject("SMS permission refused");
    }

    private void doSend(PluginCall call) {
        JSArray to = call.getArray("to");
        String text = call.getString("text");
        if (to == null || to.length() == 0 || text == null || text.isEmpty()) {
            call.reject("to and text are required");
            return;
        }
        try {
            Context ctx = getContext();
            SmsManager sms = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                ? ctx.getSystemService(SmsManager.class)
                : SmsManager.getDefault();
            ArrayList<String> parts = sms.divideMessage(text);
            JSArray out = new JSArray();
            for (int n = 0; n < to.length(); n++) {
                String number = to.getString(n);
                String key = "sms-" + NEXT.getAndIncrement();
                ArrayList<PendingIntent> sentIntents = new ArrayList<>();
                ArrayList<PendingIntent> deliveredIntents = new ArrayList<>();
                for (int p = 0; p < parts.size(); p++) {
                    sentIntents.add(intent(ctx, ACTION_SENT, key, number));
                    deliveredIntents.add(intent(ctx, ACTION_DELIVERED, key, number));
                }
                synchronized (pending) {
                    pending.put(key, new int[] { parts.size(), parts.size() });
                }
                sms.sendMultipartTextMessage(number, null, parts, sentIntents, deliveredIntents);
                JSObject m = new JSObject();
                m.put("key", key);
                m.put("to", number);
                m.put("parts", parts.size());
                out.put(m);
            }
            JSObject ret = new JSObject();
            ret.put("messages", out);
            call.resolve(ret);
        } catch (Exception e) {
            call.reject(e.getClass().getSimpleName() + ": " + e.getMessage());
        }
    }

    private static int code = 0;

    private static PendingIntent intent(Context ctx, String action, String key, String to) {
        Intent i = new Intent(action).setPackage(ctx.getPackageName());
        i.putExtra("key", key);
        i.putExtra("to", to);
        return PendingIntent.getBroadcast(
            ctx,
            ++code,
            i,
            PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE
        );
    }
}
