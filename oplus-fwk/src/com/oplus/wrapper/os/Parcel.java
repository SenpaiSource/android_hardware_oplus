package com.oplus.wrapper.os;

public class Parcel {

    private final android.os.Parcel mParcel;

    public Parcel(android.os.Parcel parcel) {
        this.mParcel = parcel;
    }

    public String[] readStringArray() {
        return this.mParcel.readStringArray();
    }
}
