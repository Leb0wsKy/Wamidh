package tn.wamidh.app;

import android.os.Bundle;

import com.getcapacitor.BridgeActivity;

public class MainActivity extends BridgeActivity {
    @Override
    public void onCreate(Bundle savedInstanceState) {
        // Station on WiFi, map tiles on mobile data (NetworkRoutesPlugin).
        registerPlugin(NetworkRoutesPlugin.class);
        // Real SMS to the configured phones on the resident alert (SmsSenderPlugin).
        registerPlugin(SmsSenderPlugin.class);
        super.onCreate(savedInstanceState);
    }
}
