# Apple Internal Keyboard / Multi-Touch Glass Trackpad (MacBookPro10,1 Early 2013 15" ANSI, bcm5974)
device.internal = 1
touch.wake = 0
cursor.mode = pointer

# Apple bcm5974 (1st-gen Broadcom capacitive controller) calibration for Android TouchpadInputMapper (libgestures):
# bcm5974 reports raw capacitive touch_major as ABS_MT_PRESSURE (200-500+ during normal motion), which otherwise
# trips libgestures's default Palm_Pressure (200), pressure-rate glitch filter (800/s), and drumroll suppression.
gestureProp.Touchpad_Stack_Version = 1
gestureProp.Palm_Pressure = 1000.0
gestureProp.Compute_Surface_Area_from_Pressure = 0
gestureProp.IIR_b0 = 1
gestureProp.IIR_b1 = 0
gestureProp.IIR_b2 = 0
gestureProp.IIR_b3 = 0
gestureProp.IIR_a1 = 0
gestureProp.IIR_a2 = 0
gestureProp.Max_Allowed_Pressure_Change_Per_Sec = 100000.0
gestureProp.Max_Hysteresis_Pressure_Per_Sec = 100000.0
gestureProp.Drumroll_Suppression_Enable = 0
gestureProp.Two_Finger_Vertical_Close_Distance_Thresh = 35.0
gestureProp.Fling_Buffer_Suppress_Zero_Length_Scrolls = 0
