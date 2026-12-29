# Controls

The bindings file decides what each key, mouse button and gamepad input does. The launcher's Controls page changes the common ones; this page describes the whole file.

- Read in the window mode only; headless runs never read or write it. When it does not exist it is written there first,
  with every default as a comment. The runner never rewrites an existing file; the menu's Controls page changes single
  lines of it, and the running game then reads it again. The path used is printed to stderr at each reading.
- An invalid line is reported once with its line number and ignored as a whole: what it would have set keeps the value
  an earlier valid line of the same section gave it, or stays at its default when there is none. The game always starts.
  This holds for every setting, binding, `[gestures]` and `[active]` line; one bad or empty input makes a whole binding
  line invalid. A line of 512 characters or more is invalid, and so is a binding line that would give the profile more
  than 96 bindings. Numbers are decimal. A key name SDL does not know is accepted without a report and never acts; one
  longer than 31 characters makes the line invalid. Of several valid lines for the same thing the last counts. A refused
  section header is reported once and the lines under it are ignored.
- In the written file a line that starts with `#` and no blank is a default. To change one, remove its `#` and the `#` of
  the section header above it, then restart. A section header alone changes nothing.
- Sections: `[profile <name>]` (up to 8), `[gestures]` and `[active]`; `#` starts a comment. A section for an existing
  profile name changes that profile.
- Profile settings: `device` (`keyboard` or `gamepad`), `channel` (1-4), `gamepad` (1-4: the gamepad slot),
  `extension` (`none`, `nunchuk` or `classic`; default `nunchuk`), `pointer` (`mouse`, `rstick`, `lstick` or `none`;
  default `mouse` for a keyboard profile and a Classic Controller gamepad profile, `rstick` for any other gamepad
  profile), `filter` (`console`, the console's smoothing, or `direct`), `pointer_speed` (picture widths per second at
  full deflection, 0.05 to 10, default 1), `roll_max` (the largest roll angle in degrees on either side of level, a
  decimal number from 1 to 180, fractions allowed, default 90; it bounds the pitch too, which never passes 90),
  `roll_hold` (`on` or `off`, default `on`: whether the roll and pitch angles stay where they were left), `rumble`
  (`on` or `off`, gamepad profiles only, default `on`).
- Roll: `roll.left` and `roll.right` turn the roll angle and stop at the profile's `roll_max` on either side. With
  `roll_hold = on` the angle stays where it is after the release, and a stick bound to `roll` turns it too: not at all
  up to a deflection of 0.15, then faster the further the stick is pushed, at full deflection as fast as a held key.
  With `roll_hold = off` the angle returns to 0 on release, and a stick sets the angle itself, `roll_max` times its
  deflection (full deflection the maximum, half deflection half of it).
- Pitch: `pitch.up` raises the front end of the Wii Remote, `pitch.down` lowers it, and a stick axis bound to `pitch`
  does both (stick up = front end up). Everything said here about the roll holds for the pitch too, each angle for
  itself; its limit is `roll_max` or 90 degrees, whichever is smaller. When the two axes of one stick turn roll and pitch,
  the smaller deflection counts only from half of the larger one on, so a push that is not quite level turns the roll
  only. With the front end pointing almost straight up or down, the roll hardly changes what the game sees, as with a
  real Wii Remote; it shows again when the pitch comes back. While a push, pull, left or right runs (also from `shove` or
  a flick), the game sees the gravity of a level Wii Remote, because it ignored shoves made at a pitch; both angles stay.
- Mouse tilt: while `tilt` is held, the mouse turns the hand and not the pointer: right and left as `roll.right` and
  `roll.left`, up and down as `pitch.up` and `pitch.down`, 225 degrees for a movement as long as the picture is high.
  The edge of the screen does not stop the movement. The pointer stays where it is, and after the release the system
  cursor is back at the place it had. With `roll_hold = off` the angles wait while `tilt` is held and return after the
  release. While a mouse flick is held too, the movement
  goes to the flick. It works in keyboard and mouse profiles only; a gamepad profile takes the line, but it never acts.
- `roll.center` levels a held roll and pitch: one press brings both angles back to 0; turning one of them meanwhile stops
  the return of that one. With `tilt` held, a mouse movement under 0.01 picture heights does not stop it. It
  works in every profile of the controller, whatever its `roll_hold`; `roll.center = none` removes it.
  `pointer.recenter` changes neither angle. Both are also 0 after the controller disconnected.
- Several profiles on one controller: a stick of a profile with `roll_hold = off` sets the angle while it is
  deflected; otherwise the inputs add up, no faster than one held key. The angle stays when a profile that holds the
  roll took part in the last turn. The largest `roll_max` among the present profiles bounds the angle, so to lower it
  set it in every profile on that controller (the keyboard profile is always present in the window mode). The twist
  gesture is added on top of the angle and is not limited by `roll_max`; the scripted controller's `roll` and
  `pitch` items are not either. A `roll_max` that is not a number from 1 to 180 is an invalid line.
- Gamepad slots: a gamepad takes the lowest free slot when it is added and keeps it until it is removed. After an unplug
  the others do not move up, so `gamepad = 2` means slot 2, not the second gamepad still connected. stderr says which
  slot each gamepad got.
- Bindings: `<target> = <input>, <input>, ...` (up to 8) or `none`; a line replaces the target's bindings.
  Inputs: `key:<SDL scancode name>` (such as `key:Space`, `key:Left Shift`; `key:F5`, `key:F6`, `key:F8`, `key:F9`, `key:F11` and, with `ALCHEMILLA_MENU=1`, `key:Escape` and `pad:guide` have no effect),
  `mouse:left|right|middle|x1|x2`,
  `pad:<button>` (`south`, `east`, `west`, `north`, `back`, `guide`, `start`, `lstick`, `rstick`, `lshoulder`,
  `rshoulder`, `dpup`, `dpdown`, `dpleft`, `dpright`), `pad:left|right` (sticks) and
  `pad:leftx|lefty|rightx|righty|ltrigger|rtrigger` (axes; above half way counts as pressed).
- A `key:` name is a key position, named as on a US keyboard, not what your layout prints on the key. The comma key,
  whose name is the list separator, is written `key:Comma` (on the keypad `key:Keypad Comma`). The backslash key is
  written with a single backslash: `key:\`.
- Targets: Wii Remote `a`, `b`, `one`, `two`, `plus`, `minus`, `home`, `up`, `down`, `left`, `right`; Nunchuk `z`,
  `c`, `stick` (a gamepad stick) and `stick.up|down|left|right`; Classic Controller `classic.a`, `classic.b`,
  `classic.x`, `classic.y`, `classic.l`, `classic.r`, `classic.zl`, `classic.zr`, `classic.plus`, `classic.minus`,
  `classic.home`, `classic.up|down|left|right`, `classic.lstick`, `classic.rstick` (and their `.up|down|left|right`),
  `classic.ltrigger`, `classic.rtrigger`; `gesture.shove|flick|push|pull|left|right|down|repeat|grab|shake|twist`;
  `roll.left`, `roll.right`, `roll` (an axis), `pitch.up`, `pitch.down`, `pitch` (an axis), `roll.center`, `tilt` (held);
  `pointer.recenter`.
- Gesture layer: `layer = <input>` names the layer input (`none` removes it), and `layer.<target> = <input>, ...` binds a
  target that applies only while the layer input is held. The layer input has no function of its own. A button (also a
  trigger or stick click used as one) keeps the meaning it had when it was pressed until it is released: pressed with
  the layer held and having a `layer.` binding it is that target only, else the plain one. A stick or axis follows the
  layer at every moment. An input without a `layer.` binding keeps its function. While the layer is held and the
  pointer stick has a `layer.` binding, the stick pointer keeps its position and recenter does nothing. A Classic
  Controller gamepad profile has no gesture layer.
- Default keyboard and mouse profile (controller 1, Wii Remote with Nunchuk, no gesture layer): mouse = pointer, left
  button or Space = A, right button or Left Shift = B, `1`, `2`, `=` (+), `-` (-), `H` (HOME), arrow keys = D-pad, `Q` =
  Z, `E` = C, `W` `A` `S` `D` = stick; gestures `F` shove, middle button (held) mouse flick, `R` pull, `Z` left, `X`
  right, `V` down, `G` repeat, `T` grab, `C` Nunchuk shake, `Tab` twist (`gesture.push` has no input: shove without the
  stick is a push); `[` and `]` roll, the backslash key levels roll and pitch, Left Ctrl (held) turns the hand with the
  mouse (`tilt`); Backspace recenters a stick pointer. `pitch.up` and `pitch.down` have no input. A bindings file that
  gives Left Ctrl another function gets both; `tilt = none` removes the tilt.
- Default gamepad profile (controller 1, Wii Remote with Nunchuk; buttons named by position, south is the lower face
  button). The right shoulder is the gesture layer:

  | Gamepad input | Alone | With the right shoulder held |
  |---|---|---|
  | left stick | Nunchuk stick | the same |
  | right stick | pointer | x axis: roll (twist), y axis: pitch (up = front end raised); the pointer holds |
  | right stick click | recenter the pointer | twist |
  | left stick click | Nunchuk shake (held) | the same |
  | left trigger | Z | the same |
  | right trigger | B | the same |
  | left shoulder | C | repeated motion (held) |
  | south | A | pull |
  | east | shove | right |
  | west | 1 | left |
  | north | 2 | push |
  | start, back, guide | +, -, HOME | the same |
  | D-pad up | D-pad up | grab |
  | D-pad down | D-pad down | pull-down |
  | D-pad left | D-pad left | level roll and pitch (`roll.center`) |
  | D-pad right | D-pad right | the same |

  A bindings file that
  gives the right stick's y axis another function under the layer gets both; `layer.pitch = none` removes the pitch. With
  `layer.roll = none` as well, the right stick moves the pointer under the layer too.
- Classic Controller: a gamepad profile with `extension = classic` maps one to one by position (east = a, south = b,
  north = x, west = y, shoulders = ZL and ZR, triggers = L and R analog with the L and R buttons at full pull, start =
  +, back = -, guide = HOME, D-pad, both sticks; pointer = mouse; rumble drives the Wii Remote's motor). The game has no
  Classic Controller support, so do not expect it to react; loading such a file prints a line saying so. A profile with
  `extension = none` has the Nunchuk layout; its Nunchuk inputs are ignored and counted.
- Active profile per controller: the gamepad profile bound to it while its gamepad is connected, else the keyboard
  profile; `[active]` lines `<channel> = <profile>|default` name it instead (a line naming a profile not bound to that
  channel is invalid). While the named profile's device is absent the default rule applies, with one line on stderr each
  time that begins. A change of the active profile that changes the extension is an attach or detach. Devices of the
  other profiles bound to the controller still drive the Wii Remote's buttons, pointer and gestures; their inputs for an
  extension not presented are ignored and counted in the report. Buttons of all devices combine, the pointer that was taken
  last counts, gestures add. A stick takes the pointer whenever it moves it and with recenter; the mouse takes it from a
  stick only by a net movement of 0.05 picture heights within 0.25 s (none counts while a flick or `tilt`
  is held), so a touch of the mouse, or the mouse leaving the window and coming back, changes nothing.
- Pointer: the game picture's rectangle maps to -1..1 on both axes (x to the right, y downwards; the screen edges the
  game uses are not measured yet); outside it the pointer is off. A stick pointer is off until its stick is first pushed
  past the dead zone or recenter is pressed; it then stays on at its last position until another pointer source takes the
  pointer. It moves at `pointer_speed` and stays inside -1..1.
- The system cursor is hidden while it is over the picture, the mouse is the pointer of a profile whose device is there,
  its controller is connected, not scripted, and the game has its pointer on; otherwise it shows. While `tilt` is held it
  is always hidden.
- Gestures add a synthetic waveform to the acceleration (pointing axis, sideways axis, gravity axis; the shake moves the
  Nunchuk alone, on all three): one-shot gestures run once per press, `repeat` and `shake` run while held, `twist` turns
  the roll. Settings in `[gestures]`: `<gesture>.peak` (g, radians for twist), `.samples` (1-400) and `.hz` (0.5-30);
  `shove` and `flick` have none. The defaults of `shake.peak` and `shake.hz` suit the game:
  lower values are a weaker shake, and a higher peak can pass for a push.
- `push`, `pull`, `left` and `right` move the Wii Remote and the Nunchuk together, because in the place tested the game
  answered only when both made the motion (without a Nunchuk the Wii Remote alone moves). `pull` and `left` were
  confirmed there; the other gestures are not all confirmed.
- `shove` is the push control: it makes one of these four by the Nunchuk stick when it is pressed. Stick up or near the
  centre (deflection under 0.3) = push, down = pull, left = left, right = right; the larger axis decides. The stick keeps
  working as a stick. The motion has the settings of the gesture it became.
- After one of these motions the game ignores the next for a while, so two of them start at least 70 samples apart (0.7 s
  at the default rate). A press that comes too early is remembered, the latest one only, and starts when the time is up.
- Mouse flick: while `gesture.flick` is held, the mouse pointer stays where it is, and a quick mouse movement (0.08 picture
  heights within 0.25 s) makes the gesture in its direction (up push, down pull, left, right). One sweep gives one
  gesture; the next counts after the mouse has rested for 0.12 s. After the release the pointer goes to the mouse at its
  next movement. It works in keyboard and mouse profiles only; a gamepad profile takes the line, but it never acts.
- A gamepad rumbles while the game runs the motor of its controller and its profile has `rumble = on`; it stops when the
  controller disconnects and at exit. `rumble = off` stops the gamepad's motors only: the game gets the same answers.
- Lines on stderr as things happen, so that they are there after a crash: each gamepad added and removed (slot, instance,
  name, type, or that it is not used); each connect, disconnect and change of profile or device type of a controller
  (retrace, channel, profile or `script` or `none`, device type); the bindings path, or that there is none. With
  `ALCHEMILLA_WPAD_LOG=1` also each change of a live controller's buttons.
- End-of-run line per controller: host samples, samples with the pointer on, gestures fired (with the number of each) and
  inputs ignored.
