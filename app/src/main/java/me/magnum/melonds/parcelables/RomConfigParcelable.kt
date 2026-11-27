package me.magnum.melonds.parcelables

import android.os.Parcel
import android.os.Parcelable
import me.magnum.melonds.domain.model.rom.config.RomConfig
import me.magnum.melonds.domain.model.rom.config.RuntimeConsoleType
import me.magnum.melonds.domain.model.rom.config.RuntimeMicSource
import me.magnum.melonds.extensions.parcelable
import java.util.UUID

class RomConfigParcelable : Parcelable {
    val romConfig: RomConfig

    constructor(romConfig: RomConfig) {
        this.romConfig = romConfig
    }

    private constructor(parcel: Parcel) {
        val consoleAndFlags = parcel.readInt()
        romConfig = RomConfig(
            runtimeConsoleType = RuntimeConsoleType.entries[consoleAndFlags and CONSOLE_MASK],
            runtimeMicSource = RuntimeMicSource.entries[parcel.readInt()],
            layoutId = parcel.readString()?.let { UUID.fromString(it) },
            gbaSlotConfig = parcel.parcelable<RomGbaSlotConfigParcelable>()!!.gbaSlotConfig,
            customName = parcel.readString(),
            rightStickAim = consoleAndFlags and RIGHT_STICK_AIM_FLAG != 0,
        )
    }

    override fun writeToParcel(dest: Parcel, flags: Int) {
        val flags = if (romConfig.rightStickAim) RIGHT_STICK_AIM_FLAG else 0
        dest.writeInt(romConfig.runtimeConsoleType.ordinal or flags)
        dest.writeInt(romConfig.runtimeMicSource.ordinal)
        dest.writeString(romConfig.layoutId?.toString())
        dest.writeParcelable(RomGbaSlotConfigParcelable(romConfig.gbaSlotConfig), 0)
        dest.writeString(romConfig.customName)
    }

    override fun describeContents(): Int {
        return 0
    }

    companion object CREATOR : Parcelable.Creator<RomConfigParcelable> {
        // Keep the parcel size stable so older saved activity state can still be read.
        private const val CONSOLE_MASK = 0xff
        private const val RIGHT_STICK_AIM_FLAG = 1 shl 8

        override fun createFromParcel(parcel: Parcel): RomConfigParcelable {
            return RomConfigParcelable(parcel)
        }

        override fun newArray(size: Int): Array<RomConfigParcelable?> {
            return arrayOfNulls(size)
        }
    }
}
