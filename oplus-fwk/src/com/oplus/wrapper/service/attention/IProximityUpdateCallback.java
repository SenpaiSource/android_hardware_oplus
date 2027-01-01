package com.oplus.wrapper.service.attention;

import android.os.IBinder;
import android.os.IInterface;
import android.os.RemoteException;

public interface IProximityUpdateCallback extends IInterface {

    void onProximityUpdate(double distance) throws RemoteException;

    abstract class Stub implements IProximityUpdateCallback {

        public static IProximityUpdateCallback wrap(
                android.service.attention.IProximityUpdateCallback callback) {
            if (callback == null) {
                return null;
            }
            return new Proxy(callback);
        }

        private static class Proxy extends Stub {
            private final android.service.attention.IProximityUpdateCallback mCallback;

            Proxy(android.service.attention.IProximityUpdateCallback callback) {
                this.mCallback = callback;
            }

            @Override
            public IBinder asBinder() {
                return this.mCallback.asBinder();
            }

            @Override
            public void onProximityUpdate(double distance) throws RemoteException {
                this.mCallback.onProximityUpdate(distance);
            }
        }
    }
}
