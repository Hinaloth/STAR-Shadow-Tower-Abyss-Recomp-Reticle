#!/usr/bin/env bash
# Stages "STAR settings.ini" for a commit with every value at the program's own (the table's fallbacks in
# src/star/options.cpp: the STAR preset, the rest as a fresh install has them), whatever the working copy says: the
# player's own settings, disc image and preset never go into git. Keep the list in step with options.cpp.
# Run from the project folder: bash tools/stage_settings.sh
set -euo pipefail
file="STAR settings.ini"
defaults=(
    resolution=3 widescreen=on fov=75 fxaa=on trilinear_filtering=off anisotropic_filtering=off smooth_60fps=on smooth_pictures=auto sharp_shadows=on near_shadows=on self_shadows=off
    shadow_walls=on flicker_filter=off glow=on crt_filter=off crt_lines=224
    text_fixes=on late_input=on analog_aim=on aim_turn_speed=100 aim_look_speed=100 reticle=off reticle_style=auto reticle_size=100
    mouse_keyboard=on mouse_sensitivity=100 mouse_live_view=on mouse_invert_y=off gun_button=toggle
    melee_swings=buttons mouse_slowdown=full debug_menu=off reticle_offset=0 record_pictures=off record_keep=5
    disc_image= preset= custom= check_updates=on
    joy_device= joy_up= joy_down= joy_left= joy_right= joy_triangle= joy_circle= joy_cross= joy_square=
    joy_l1= joy_l2= joy_r1= joy_r2= joy_select= joy_start= joy_lstick_up= joy_lstick_right= joy_l3=
    joy_rstick_up= joy_rstick_right= joy_r3=
    "bind_move_forward=W, Up"
    "bind_move_back=S, Down"
    "bind_strafe_left=A, Left"
    "bind_strafe_right=D, Right"
    "bind_walk=LeftShift"
    "bind_fire=MouseLeft"
    "bind_gun=MouseRight"
    "bind_swing_view=MouseLeft"
    "bind_swing_flick=MouseRight"
    "bind_swing_right_left=MouseLeft"
    "bind_swing_left_right=MouseRight"
    "bind_stab=WheelUp"
    "bind_overhead=WheelDown"
    "bind_switch_weapons=R, Tab, Wheel"
    "bind_magic=Q, MouseMiddle"
    "bind_use_item=F"
    "bind_act=E, Space, Return, Keypad+Enter"
    "bind_menu=Escape, Backspace"
    "bind_pause=P"
)
script=(-e 's/\r$//')
for pair in "${defaults[@]}"; do
    name="${pair%%=*}"
    value="${pair#*=}"
    if [ -n "$value" ]; then
        script+=(-e "s/^${name} = .*\$/${name} = ${value}/")
    else
        script+=(-e "s/^${name} = .*\$/${name} =/")
    fi
done
hash=$(sed "${script[@]}" "$file" | git hash-object -w --stdin)
git update-index --cacheinfo 100644,"$hash","$file"
echo "staged $file with the default values ($hash)"
