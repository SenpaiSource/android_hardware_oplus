package com.oplus.wrapper.service.attention;

import android.os.IBinder;
import android.os.IInterface;
import android.os.RemoteException;

public interface IAttentionService extends IInterface {

    void cancelAttentionCheck(IAttentionCallback callback) throws RemoteException;

    void checkAttention(IAttentionCallback callback) throws RemoteException;

    void onStartProximityUpdates(IProximityUpdateCallback callback) throws RemoteException;

    void onStopProximityUpdates() throws RemoteException;

    abstract class Stub implements IAttentionService {

        private final android.service.attention.IAttentionService.Stub mStub =
                new android.service.attention.IAttentionService.Stub() {
                    @Override
                    public void checkAttention(
                            android.service.attention.IAttentionCallback callback)
                            throws RemoteException {
                        IAttentionService.Stub.this.checkAttention(
                                IAttentionCallback.Stub.wrap(callback));
                    }

                    @Override
                    public void cancelAttentionCheck(
                            android.service.attention.IAttentionCallback callback)
                            throws RemoteException {
                        IAttentionService.Stub.this.cancelAttentionCheck(
                                IAttentionCallback.Stub.wrap(callback));
                    }

                    @Override
                    public void onStartProximityUpdates(
                            android.service.attention.IProximityUpdateCallback callback)
                            throws RemoteException {
                        IAttentionService.Stub.this.onStartProximityUpdates(
                                IProximityUpdateCallback.Stub.wrap(callback));
                    }

                    @Override
                    public void onStopProximityUpdates() throws RemoteException {
                        IAttentionService.Stub.this.onStopProximityUpdates();
                    }
                };

        public Stub() {}

        @Override
        public IBinder asBinder() {
            return this.mStub.asBinder();
        }
    }
}
