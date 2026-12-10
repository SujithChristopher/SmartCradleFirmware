Intended flow of action (algorithm):

* A push button is pressed (or a motion sensor gets triggered) to open the front door latch.
* The front door is opened ( sensed by a limit switch 1), MCU switches on the light and the camera starts recording.
* The baby is placed on the cradle (sensed by force transducer).
* The front door is closed ( if not the front door automatically closed because of the spring hinges) and it is sensed by the limit switch 1 state.
* The solenoid latch closes.
* From the force transducer input and the limit switch 1 state (front door closed), the MCU: switches ON the exhaust fan, keeps the light ON, triggers the alarm through RF module, sends a message to the mobile numbers through wifi, changes the indicator LED color from blue to green.
* Authorised person first checks the cabin throughout the peep window to confirm if it is a baby.
* Opens the back door (manually)(buzzer starts beeping to indicate that the door is opened), shows their face to the camera and takes the baby out (by lifting the crate).
* Closes the back door (buzzer stops beeping), indicator LED changes colour from green to red (remains red till the system is reset).
* The crate is cleaned, replaced on the force platform, the cabin is visually checked and the system is reset by pressing a button. 


Cases when the front cannot be opened (no access to drop the baby)

1\. When the back door is kept open for some reason (sensed by limit switch 2 on the back door).

2\. When the temperature inside the cabin is 40 or more degree celsius.

3\. when the device is powered down/ under maintenance.

4\. when the system is not reset after a baby is taken out.



Case scenarios

1\. when the back door is opened (sensed by limit switch 2): a buzzer beeps, front door is kept locked (solenoid latch OFF), Light is switched ON, indicator LED **turns red**.

2\. When the front door is opened and something is placed on the crate (sensed by loadcell but less than the threshold for baby) and the door is closed (sensed by limit switch 1): LED turns red, alarm is triggered, warning message is sent t o the mobile numbers.

3\. when the front door is opened and jammed (Limit switch 1 open state is constant for x amount of time) the indicator LED changes color to red, alarm is triggered, warning message is sent to the mobile numbers.

Technical aspect in terms of how sensors and other components should act:

Camera
1. Camera starts recording: when front door is opened (limit switch 1 state).
2. Stops recording:
 when the baby is removed (force sensor reading drops to negative) and the back door is closed.
 Incase force sensor is not triggered but the door is closed.
3. In case the force sensor is triggered but less than the threshold force it continues to record till the back door is opened and the system reset button is pressed.

Temperature sensor
Powered ON, continously senses the inside temperature

Motion sensor/ push button
In Default state - Solenoid latch remains closed and the door cannot be opened

Force sensor
Continuously reads force values
Based on the values MCU takes action: baby threshold value, below baby threshold value but more than zero, below zero.

Light
Switches ON when limit switch 1 or limit switch 2 state changes 
Remains ON or OFF based on the force sensor value and limit switch state.

Fan
Switches ON or OFF based on the force sensor and limit switch 1 state.

LED indictor
Blue color - default
Green color - baby placed inside
Red color - for error states or system reset indication




