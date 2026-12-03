-keep,includedescriptorclasses class org.vclient.pojavcontrols.** { *; }

-keep class org.vclient.pojavcontrols.CustomControls {
    !static !transient <fields>;
    <init>();
}

-keep class org.vclient.pojavcontrols.ControlData {
    !static !transient <fields>;
    <init>();
}

-keep class org.vclient.pojavcontrols.ControlDrawerData {
    !static !transient <fields>;
    <init>();
}

-keep class org.vclient.pojavcontrols.ControlJoystickData {
    !static !transient <fields>;
    <init>();
}

-keep enum org.vclient.pojavcontrols.ControlDrawerData$Orientation { *; }
