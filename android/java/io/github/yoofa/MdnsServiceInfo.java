/*
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 */

package io.github.yoofa;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/** Platform-neutral DNS-SD service data used by the Java and native mDNS APIs. */
public final class MdnsServiceInfo {
    private final String serviceName;
    private final String serviceType;
    private final String domain;
    private final String hostName;
    private final String[] addresses;
    private final int port;
    private final Map<String, byte[]> txtRecords;

    public MdnsServiceInfo(
            String serviceName,
            String serviceType,
            String domain,
            String hostName,
            String[] addresses,
            int port,
            Map<String, byte[]> txtRecords) {
        this.serviceName = serviceName;
        this.serviceType = serviceType;
        this.domain = domain;
        this.hostName = hostName;
        this.addresses = addresses == null ? new String[0] : addresses.clone();
        this.port = port;
        this.txtRecords = copyTxtRecords(txtRecords);
    }

    public String getServiceName() {
        return serviceName;
    }

    public String getServiceType() {
        return serviceType;
    }

    public String getDomain() {
        return domain;
    }

    public String getHostName() {
        return hostName;
    }

    public String[] getAddresses() {
        return addresses.clone();
    }

    public int getPort() {
        return port;
    }

    public Map<String, byte[]> getTxtRecords() {
        return copyTxtRecords(txtRecords);
    }

    private static Map<String, byte[]> copyTxtRecords(Map<String, byte[]> source) {
        Map<String, byte[]> copy = new LinkedHashMap<>();
        if (source != null) {
            for (Map.Entry<String, byte[]> entry : source.entrySet()) {
                copy.put(entry.getKey(), entry.getValue().clone());
            }
        }
        return Collections.unmodifiableMap(copy);
    }
}
