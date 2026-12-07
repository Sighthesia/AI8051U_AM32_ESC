#!/usr/bin/env python3
"""Compile actual setInput/startMotor bodies with hardware stubs plus tone tests.

Extract only the named production functions so the rest of the MCU header tree
is not replaced by a copy of the algorithm. Stub counters represent pin writes.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def function(path, name):
    text = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(), flags=re.S)
    start = text.index("void " + name + "(")
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--negative-start", action="store_true", help="prove the old polling-mode startup fails")
    args = parser.parse_args()
    source = r'''
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "escbus_tone.h"
#define ESC_BUS_EXTERNAL_RX 1
#define PWM_MAX_ARR 1665
#define DEAD_TIME 30
#define MAXIMUM_RPM_SPEED_CONTROL 20000
#define MINIMUM_RPM_SPEED_CONTROL 100
struct { struct {
 int bi_direction, rc_car_reverse, dir_reversed, stuck_rotor_protection;
 int use_sine_start, sine_mode_changeover_thottle_level, stall_protection;
 int comp_pwm, brake_on_stop, auto_advance, motor_poles, drag_brake_strength;
 int beep_volume, low_voltage_cut_off;
} eeppack; } eepromBuffer;
int armed, running, old_routine, stepper_sine, forward, prop_brake_active;
int inputSet;
int armed_timeout_count, zero_input_count, motor_permitted, tone_calls;
#define LOOP_FREQUENCY_HZ 20000
int directAppMotorEnablePermitted(void) {return motor_permitted;}
int LOW_VOLTAGE_CUTOFF, battery_voltage, cell_count=6, low_cell_volt_cutoff=330;
#define DIRECT_APP_BLOCKERS_OPEN 0
#define DIRECT_APP_BLOCKER_B2 0x02
#define DIRECT_APP_BLOCKER_B3 0x04
#define DIRECT_APP_BLOCKER_B4 0x08
#define DIRECT_APP_BLOCKER_B5 0x10
#define DIRECT_APP_MOTOR_ENABLE_ACK 1
uint8_t direct_app_nfault_asserted;
void escbusAppArmingToneStart(void) {tone_calls++;}
int ushot, return_to_center, reverse_speed_threshold, brushed_direction_set;
uint16_t zero_crosses;
int bad_count, step, commutation_interval, bemf_timeout_happened, bemf_timeout;
int input, adjusted_input, newinput, last_input, servo_dead_band, reversing_dead_band;
int use_speed_control_loop, drive_by_rpm, target_e_com_time, input_override;
struct {int error, integral;} speedPid;
int duty_cycle, duty_cycle_setpoint, min_startup_duty=120, last_duty_cycle;
int startup_max_duty_cycle=200, duty_cycle_maximum=2000, minimum_duty_cycle=30;
int use_current_limit, use_current_limit_adjust, stall_protection_adjust;
int play_tone_flag, prop_brake_duty_cycle, enter_sine_angle, phase_A_position;
int phase_B_position, phase_C_position, escbus_starts, phase_writes, phase_enabled;
int comparator_enabled, interval_timer, lastzctime, thiszctime, advance;
int temp_advance, auto_advance_level, waitTime, timer_irq;
#define DISABLE_COM_TIMER_INT() (timer_irq=0)
void allOff(void) {phase_enabled=0;}
void maskPhaseInterrupts(void) {comparator_enabled=0;}
void enableCompInterrupts(void) {comparator_enabled=1;}
void commutate(void) {phase_writes++;phase_enabled=1;}
#define SET_INTERVAL_TIMER_COUNT(n) (interval_timer=(n))
void fullBrake(void) {}
void proportionalBrake(void) {}
void playDefaultTone(void) {}
void playChangedTone(void) {}
void playBeaconTune3(void) {}
void playInputTune2(void) {}
int getAbsDif(int a,int b) {return a>b?a-b:b-a;}
int32_t map(int32_t x,int32_t lo,int32_t hi,int32_t a,int32_t b) {
 if(x<lo)x=lo;
 if(x>hi)x=hi;
 return (x-lo)*(b-a)/(hi-lo)+a;
}
'''
    app = ROOT / "firmware/Src/escbus_app.c"
    app_no_comments = re.sub(r"/\*.*?\*/|//[^\n]*", "", app.read_text(), flags=re.S)
    assert "ENABLE_COM_TIMER_INT" not in app_no_comments, (
        "escbus_app.c must never re-enable COM timer IRQ directly; "
        "only SET_AND_ENABLE_COM_INT() after a valid zero-cross may set ET0"
    )
    stopping = function(app, "escbusAppStop")
    assert stopping.index("maskPhaseInterrupts();") < stopping.index("DISABLE_COM_TIMER_INT();")
    assert stopping.index("DISABLE_COM_TIMER_INT();") < stopping.index("allOff();")
    source += function(ROOT / "firmware/Src/main.c", "directAppReleaseArmTick") + "\n"
    source += function(ROOT / "firmware/Src/main.c", "startMotor") + "\n"
    source += function(ROOT / "firmware/Src/main.c", "PeriodElapsedCallback") + "\n"
    input_function = function(ROOT / "firmware/Mcu/8051u/Src/input.c", "setInput")
    if args.negative_start:
        input_function = input_function.replace("                startMotor();", "                if (!old_routine) { startMotor(); }", 1)
    source += input_function + "\n"
    source += r'''
int main(void) {
 escbus_tone_t tone;
 unsigned cycle, i;
 for (cycle=0; cycle<2; cycle++) {
  eepromBuffer.eeppack.low_voltage_cut_off = 1;
  inputSet=1; zero_input_count=200; battery_voltage=1979; motor_permitted=1;
  for (i=0; i<LOOP_FREQUENCY_HZ+2; i++) directAppReleaseArmTick();
  assert(!armed && armed_timeout_count==0);
  eepromBuffer.eeppack.low_voltage_cut_off = 0;
  for (i=0; i<=LOOP_FREQUENCY_HZ; i++) directAppReleaseArmTick();
  assert(armed);
  armed=0; armed_timeout_count=0;
  eepromBuffer.eeppack.low_voltage_cut_off = 1;
  battery_voltage=1980;
  for (i=0; i<LOOP_FREQUENCY_HZ/2; i++) directAppReleaseArmTick();
  adjusted_input=48;
  directAppReleaseArmTick();
  assert(!armed && armed_timeout_count==0);
  adjusted_input=0;
  for (i=0; i<LOOP_FREQUENCY_HZ; i++) directAppReleaseArmTick();
  assert(!armed);
  motor_permitted=0;
  directAppReleaseArmTick();
  assert(!armed);
  motor_permitted=1;
  for (i=0; i<LOOP_FREQUENCY_HZ+1; i++) directAppReleaseArmTick();
  assert(armed && tone_calls==0);
  armed=0; inputSet=0;
  directAppReleaseArmTick();
  assert(!armed && armed_timeout_count==0);
 }
 inputSet=1; armed_timeout_count=LOOP_FREQUENCY_HZ; LOW_VOLTAGE_CUTOFF=1;
 directAppReleaseArmTick();
 assert(!armed && armed_timeout_count==0);
 escbus_tone_cancel(&tone);
 assert(tone.stage==0);
 for(cycle=0;cycle<3;cycle++) {
  escbus_tone_start(&tone);
  assert(tone.stage==1);
  for(i=0;i<1999;i++) assert(escbus_tone_tick(&tone,1,2000)==1);
  assert(escbus_tone_tick(&tone,1,2000)==2);
  for(i=0;i<1999;i++) assert(escbus_tone_tick(&tone,1,2000)==2);
  assert(escbus_tone_tick(&tone,1,2000)==3);
  for(i=0;i<1999;i++) assert(escbus_tone_tick(&tone,1,2000)==3);
  assert(escbus_tone_tick(&tone,1,2000)==0);
 }
 escbus_tone_start(&tone);
 assert(escbus_tone_tick(&tone,0,2000)==0);
 escbus_tone_start(&tone);
 escbus_tone_cancel(&tone);
 assert(escbus_tone_tick(&tone,1,2000)==0);
 for(cycle=0;cycle<3;cycle++) {
  armed=1;running=0;newinput=0;
  setInput();
  assert(old_routine==1 && !phase_enabled && !running);
  newinput=47+26*2000/255;
  setInput();
  assert(newinput==250 && input==250);
  assert(running && phase_enabled && phase_writes==(int)cycle+1);
  assert(escbus_starts==(int)cycle+1 && comparator_enabled==0);
  assert(duty_cycle_setpoint<=200);
  setInput();
  assert(phase_writes==(int)cycle+1); /* No repeated first-step kick. */
  armed=0;running=0;newinput=adjusted_input=input=0;allOff();
  timer_irq=1;
  PeriodElapsedCallback();
  assert(!timer_irq && !phase_enabled && phase_writes==(int)cycle+1);
 }
 puts("Production setInput/startMotor: zero-to-first-commutation/restart/cap passed; tone boundaries/cancel passed");
 return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="escbus-motor-state-") as temp:
        src = Path(temp) / "test.c"
        binary = Path(temp) / "test"
        src.write_text(source)
        subprocess.run(["cc", "-std=c90", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "firmware/Inc"),
                        str(src), "-o", str(binary)], check=True)
        result = subprocess.run([str(binary)], capture_output=True, text=True)
        if args.negative_start:
            assert result.returncode != 0, "Old startup unexpectedly passed"
            assert "phase_enabled" in result.stderr, result.stderr
            print("Negative regression: old polling-mode gate fails the first-phase assertion as expected")
        else:
            print(result.stdout, end="")
            if result.returncode:
                raise RuntimeError(result.stderr)


if __name__ == "__main__":
    main()
