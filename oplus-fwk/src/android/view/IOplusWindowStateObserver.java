package android.view;

import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Parcel;
import android.os.RemoteException;

public interface IOplusWindowStateObserver extends IInterface {

    void onWindowStateChange(Bundle bundle) throws RemoteException;

    abstract class Stub extends Binder implements IOplusWindowStateObserver {

        private static final String DESCRIPTOR = "android.view.IOplusWindowStateObserver";
        static final int TRANSACTION_onWindowStateChange = IBinder.FIRST_CALL_TRANSACTION;

        public Stub() {
            attachInterface(this, DESCRIPTOR);
        }

        @Override
        public IBinder asBinder() {
            return this;
        }

        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            if (code == INTERFACE_TRANSACTION) {
                reply.writeString(DESCRIPTOR);
                return true;
            }
            if (code == TRANSACTION_onWindowStateChange) {
                data.enforceInterface(DESCRIPTOR);
                Bundle bundle = data.readInt() != 0
                        ? Bundle.CREATOR.createFromParcel(data) : null;
                onWindowStateChange(bundle);
                return true;
            }
            return super.onTransact(code, data, reply, flags);
        }
    }
}
