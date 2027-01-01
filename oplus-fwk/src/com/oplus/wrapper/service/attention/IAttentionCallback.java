package com.oplus.wrapper.service.attention;

import android.os.IBinder;
import android.os.IInterface;
import android.os.RemoteException;

public interface IAttentionCallback extends IInterface {

    void onSuccess(int result, long timestamp) throws RemoteException;

    void onFailure(int error) throws RemoteException;

    abstract class Stub implements IAttentionCallback {

        public static IAttentionCallback wrap(
                android.service.attention.IAttentionCallback callback) {
            if (callback == null) {
                return null;
            }
            return new Proxy(callback);
        }

        private static class Proxy extends Stub {
            private final android.service.attention.IAttentionCallback mCallback;

            Proxy(android.service.attention.IAttentionCallback callback) {
                this.mCallback = callback;
            }

            @Override
            public IBinder asBinder() {
                return this.mCallback.asBinder();
            }

            @Override
            public void onSuccess(int result, long timestamp) throws RemoteException {
                this.mCallback.onSuccess(result, timestamp);
            }

            @Override
            public void onFailure(int error) throws RemoteException {
                this.mCallback.onFailure(error);
            }
        }
    }
}
