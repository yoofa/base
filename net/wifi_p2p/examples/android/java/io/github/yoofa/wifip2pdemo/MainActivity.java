/*
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.wifip2pdemo;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ListView;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/** Minimal Android test UI driving C++ {@code WifiP2pManager} via JNI. */
public class MainActivity extends Activity implements WifiP2pDemoController.UiListener {
    private static final int REQ_PERMISSIONS = 1001;
    private static final int ECHO_PORT = 9999;

    private WifiP2pDemoController controller;

    private EditText editDeviceName;
    private EditText editWfdHex;
    private TextView txtStatus;
    private TextView txtLog;
    private ScrollView scrollLog;
    private ArrayAdapter<String> peerAdapter;
    private final List<String> peerDisplayItems = new ArrayList<>();
    private final List<String> peerAddresses = new ArrayList<>();

    private String localDevSummary = "-";
    private String groupRole = "-";
    private String groupIface = "-";
    private String localIp = "-";
    private String peerIp = "-";

    private volatile ServerSocket echoServerSocket;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        editDeviceName = findViewById(R.id.edit_device_name);
        editWfdHex = findViewById(R.id.edit_wfd_hex);
        txtStatus = findViewById(R.id.txt_status);
        txtLog = findViewById(R.id.txt_log);
        scrollLog = findViewById(R.id.scroll_log);

        ListView listPeers = findViewById(R.id.list_peers);
        peerAdapter =
                new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, peerDisplayItems);
        listPeers.setAdapter(peerAdapter);

        controller = new WifiP2pDemoController(this, this);
        requestNeededPermissions();

        Button btnInit = findViewById(R.id.btn_init);
        btnInit.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        requestNeededPermissions();
                        appendLog("Initialize -> " + controller.initialize());
                    }
                });

        Button btnShutdown = findViewById(R.id.btn_shutdown);
        btnShutdown.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        stopEchoServer();
                        controller.shutdown();
                        resetGroupUi();
                        peerDisplayItems.clear();
                        peerAddresses.clear();
                        peerAdapter.notifyDataSetChanged();
                        appendLog("Shutdown complete");
                    }
                });

        Button btnSetName = findViewById(R.id.btn_set_name);
        btnSetName.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        String name = editDeviceName.getText().toString().trim();
                        appendLog(
                                "SetDeviceName(" + name + ") -> " + controller.setDeviceName(name));
                    }
                });

        Button btnWfdEnable = findViewById(R.id.btn_wfd_enable);
        btnWfdEnable.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        String hex = editWfdHex.getText().toString().trim();
                        appendLog("SetWfdSubelements(" + hex + ") -> " + controller.setWfdHex(hex));
                    }
                });

        Button btnWfdDisable = findViewById(R.id.btn_wfd_disable);
        btnWfdDisable.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("Disable WFD -> " + controller.setWfdHex(""));
                    }
                });

        Button btnDiscover = findViewById(R.id.btn_discover);
        btnDiscover.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("StartDiscovery -> " + controller.startDiscovery());
                    }
                });

        Button btnStopDiscover = findViewById(R.id.btn_stop_discover);
        btnStopDiscover.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("StopDiscovery -> " + controller.stopDiscovery());
                    }
                });

        Button btnListen = findViewById(R.id.btn_listen);
        btnListen.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("StartListen -> " + controller.startListen());
                    }
                });

        Button btnStopListen = findViewById(R.id.btn_stop_listen);
        btnStopListen.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("StopListen -> " + controller.stopListen());
                    }
                });

        Button btnCancel = findViewById(R.id.btn_cancel);
        btnCancel.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("CancelConnect -> " + controller.cancelConnect());
                    }
                });

        Button btnDisconnect = findViewById(R.id.btn_disconnect);
        btnDisconnect.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        appendLog("Disconnect -> " + controller.disconnect());
                    }
                });

        Button btnEchoSrv = findViewById(R.id.btn_echo_server);
        btnEchoSrv.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        toggleEchoServer();
                    }
                });

        Button btnEchoPing = findViewById(R.id.btn_echo_ping);
        btnEchoPing.setOnClickListener(
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        sendEchoPing();
                    }
                });

        listPeers.setOnItemClickListener(
                new AdapterView.OnItemClickListener() {
                    @Override
                    public void onItemClick(
                            AdapterView<?> parent, View view, int position, long id) {
                        if (position >= 0 && position < peerAddresses.size()) {
                            String mac = peerAddresses.get(position);
                            appendLog("Connect(" + mac + ") -> " + controller.connectPeer(mac));
                        }
                    }
                });
    }

    @Override
    protected void onDestroy() {
        stopEchoServer();
        if (controller != null) {
            controller.destroy();
            controller = null;
        }
        super.onDestroy();
    }

    private void requestNeededPermissions() {
        List<String> missing = new ArrayList<>();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            if (checkSelfPermission(Manifest.permission.NEARBY_WIFI_DEVICES)
                    != PackageManager.PERMISSION_GRANTED) {
                missing.add(Manifest.permission.NEARBY_WIFI_DEVICES);
            }
        }
        if (checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.ACCESS_FINE_LOCATION);
        }
        if (!missing.isEmpty()) {
            requestPermissions(missing.toArray(new String[0]), REQ_PERMISSIONS);
        }
    }

    @Override
    public void onPeersChanged(
            final String[] addresses, final String[] names, final String[] wfdHexList) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        peerDisplayItems.clear();
                        peerAddresses.clear();
                        for (int i = 0; i < addresses.length; i++) {
                            peerAddresses.add(addresses[i]);
                            String wfd =
                                    (wfdHexList[i] == null || wfdHexList[i].isEmpty())
                                            ? ""
                                            : (" [WFD:" + wfdHexList[i] + "]");
                            peerDisplayItems.add(names[i] + " (" + addresses[i] + ")" + wfd);
                        }
                        peerAdapter.notifyDataSetChanged();
                        appendLog("Peers updated: " + addresses.length);
                    }
                });
    }

    @Override
    public void onGroupStarted(
            final String interfaceName, final String role, final String groupOwnerAddr) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        groupRole = role;
                        groupIface = interfaceName;
                        updateStatusBanner();
                        appendLog(
                                "GroupStarted: iface="
                                        + interfaceName
                                        + " role="
                                        + role
                                        + " go="
                                        + groupOwnerAddr);
                    }
                });
    }

    @Override
    public void onConnectionReady(
            final String interfaceName,
            final String role,
            final String peerDeviceAddr,
            final String newLocalIp,
            final String newPeerIp) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        groupRole = role;
                        groupIface = interfaceName;
                        localIp = newLocalIp;
                        peerIp = newPeerIp;
                        updateStatusBanner();
                        appendLog(
                                "ConnectionReady: local="
                                        + newLocalIp
                                        + " peer="
                                        + newPeerIp
                                        + " peerDev="
                                        + peerDeviceAddr);
                    }
                });
    }

    @Override
    public void onDisconnected() {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        resetGroupUi();
                        appendLog("Disconnected");
                    }
                });
    }

    @Override
    public void onError(final int errorCode, final String errorText) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        appendLog("Error: " + errorText + " (" + errorCode + ")");
                    }
                });
    }

    @Override
    public void onLocalDeviceChanged(
            final String deviceName, final String deviceAddress, final String wfdHex) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        localDevSummary =
                                (deviceName.isEmpty() ? "?" : deviceName)
                                        + (deviceAddress.isEmpty() ? "" : ("/" + deviceAddress));
                        updateStatusBanner();
                        appendLog(
                                "LocalDevice: "
                                        + localDevSummary
                                        + (wfdHex.isEmpty() ? "" : (" wfd=" + wfdHex)));
                    }
                });
    }

    @Override
    public void onLogEvent(final String message) {
        runOnUiThread(
                new Runnable() {
                    @Override
                    public void run() {
                        appendLog(message);
                    }
                });
    }

    private void resetGroupUi() {
        groupRole = "-";
        groupIface = "-";
        localIp = "-";
        peerIp = "-";
        updateStatusBanner();
    }

    private void updateStatusBanner() {
        txtStatus.setText(
                String.format(
                        Locale.US,
                        "Local: %s | Role: %s | Iface: %s\nLocal IP: %s | Peer IP: %s",
                        localDevSummary,
                        groupRole,
                        groupIface,
                        localIp,
                        peerIp));
    }

    private void appendLog(String line) {
        String ts = new SimpleDateFormat("HH:mm:ss", Locale.US).format(new Date());
        txtLog.append("[" + ts + "] " + line + "\n");
        scrollLog.post(
                new Runnable() {
                    @Override
                    public void run() {
                        scrollLog.fullScroll(View.FOCUS_DOWN);
                    }
                });
    }

    private void toggleEchoServer() {
        if (echoServerSocket != null) {
            stopEchoServer();
            appendLog("TCP Echo server stopped");
            return;
        }
        Thread serverThread =
                new Thread(
                        new Runnable() {
                            @Override
                            public void run() {
                                try (ServerSocket ss = new ServerSocket(ECHO_PORT)) {
                                    echoServerSocket = ss;
                                    onLogEvent("TCP Echo server listening on :" + ECHO_PORT);
                                    while (!ss.isClosed()) {
                                        try (Socket client = ss.accept();
                                                BufferedReader in =
                                                        new BufferedReader(
                                                                new InputStreamReader(
                                                                        client.getInputStream(),
                                                                        StandardCharsets.UTF_8));
                                                PrintWriter out =
                                                        new PrintWriter(
                                                                new OutputStreamWriter(
                                                                        client.getOutputStream(),
                                                                        StandardCharsets.UTF_8),
                                                                true)) {
                                            String msg = in.readLine();
                                            if (msg != null) {
                                                out.println(msg);
                                                onLogEvent(
                                                        "EchoServer rx from "
                                                                + client.getInetAddress()
                                                                        .getHostAddress()
                                                                + ": "
                                                                + msg);
                                            }
                                        }
                                    }
                                } catch (IOException e) {
                                    if (echoServerSocket != null) {
                                        onLogEvent("EchoServer closed: " + e.getMessage());
                                    }
                                } finally {
                                    echoServerSocket = null;
                                }
                            }
                        },
                        "p2p-echo-srv");
        serverThread.setDaemon(true);
        serverThread.start();
    }

    private void stopEchoServer() {
        ServerSocket ss = echoServerSocket;
        echoServerSocket = null;
        if (ss != null) {
            try {
                ss.close();
            } catch (IOException ignored) {
                // Ignored.
            }
        }
    }

    private void sendEchoPing() {
        final String target = peerIp;
        if (target == null || target.isEmpty() || "-".equals(target)) {
            appendLog("Echo Ping requires Peer IP (wait for ConnectionReady)");
            return;
        }
        Thread t =
                new Thread(
                        new Runnable() {
                            @Override
                            public void run() {
                                try (Socket s = new Socket()) {
                                    s.connect(new InetSocketAddress(target, ECHO_PORT), 3000);
                                    s.setSoTimeout(3000);
                                    PrintWriter out =
                                            new PrintWriter(
                                                    new OutputStreamWriter(
                                                            s.getOutputStream(),
                                                            StandardCharsets.UTF_8),
                                                    true);
                                    BufferedReader in =
                                            new BufferedReader(
                                                    new InputStreamReader(
                                                            s.getInputStream(),
                                                            StandardCharsets.UTF_8));
                                    out.println("hello-from-android");
                                    String reply = in.readLine();
                                    onLogEvent("Echo reply from " + target + ": " + reply);
                                } catch (IOException e) {
                                    onLogEvent("Echo Ping failed: " + e.getMessage());
                                }
                            }
                        },
                        "p2p-echo-client");
        t.start();
    }
}
