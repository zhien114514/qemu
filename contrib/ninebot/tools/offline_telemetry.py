"""Pure offline TFT telemetry/control model for the original 0.2.2.3.
No CAN conversion is claimed. See probe/telemetry_wire/FINDINGS.md.
FD subscription ACK: 05/FD [topic, status]. FE pushes pack LSB-first in
subscription order; widths include non-byte-aligned flags. Never use on a car.
"""
import json
import math
import os
import time
from pathlib import Path

TOPICS = json.loads(Path(__file__).with_name('telemetry_topics.json').read_text(encoding='utf8'))
FIELDS = {int(f['hash'], 16): f for t in TOPICS.values() for f in t['fields']}
BY_NAME = {f['name']: int(f['hash'],16) for f in FIELDS.values() if f['name']}

def pack_topic(topic, fields, values):
    """topic ID plus integer fields, in advertised order; signed values mask."""
    packed, shift = topic, 8
    for field_hash, width in fields:
        value = values.get(field_hash, 0)
        if not isinstance(value, int) or not -(1 << (width-1)) <= value < (1 << width):
            raise ValueError('telemetry value outside its declared width')
        packed |= (value & ((1 << width)-1)) << shift
        shift += width
    return packed.to_bytes((shift+7)//8, 'little')

class OfflineTelemetry:
    def __init__(self, path, encode, log=None):
        self.path = os.fspath(path)
        self.encode = encode
        self.log = log or (lambda s: None)
        self.subscriptions = {}
        self.values = {}
        self.ready = False
        self.last_key_seq = None
        self.last_turn_word = None
        self.last_time_seq = None
        self.last_custom_seq = None
        self.last_weather_seq = None
        self.last_tpms_bind_seq = None
        self.time_sync_base = None
        self.time_sync_monotonic = None
        self.last_poll = float('-inf')
        self.last_push = float('-inf')
        self.last_warning = None
        self.signature = None
        # Explicit simulator fixture: denominator gives a percent scale, not W.
        for key, value in {'max_positive_power':1000, 'max_negative_power':1000,
                           'battery_total':100, 'battery1_electric_quantity':100,
                           'battery1_in_use':1, 'gear_state':2, 'speed_unit':0}.items():
            if key in BY_NAME: self.values[BY_NAME[key]] = value

    def subscribe(self, src, payload):
        if not payload or len(payload) < 7 or (len(payload)-2) % 5:
            return []
        topic = payload[0]
        if src != 0x23 or topic not in range(4):
            return []
        fields = [(int.from_bytes(payload[o:o+4], 'little'), payload[o+4])
                  for o in range(2,len(payload),5)]
        # Only acknowledge layouts whose fields are known from this firmware.
        valid = (len(fields) <= 48 and len({h for h,w in fields}) == len(fields)
                 and all(h in FIELDS and FIELDS[h]['bits'] == w for h,w in fields)
                 and (sum(w for h,w in fields)+15)//8 <= 255)
        if valid:
            self.subscriptions[topic] = fields
        else:
            self.subscriptions.pop(topic, None)
        self.log('[offline telemetry] subscribe topic=%d fields=%d accepted=%s' %
                 (topic,len(fields),valid))
        return [self.encode(1,src,5,0xfd,bytes([topic,0 if valid else 2]))]

    @staticmethod
    def number(state, name, lo, hi):
        n = state[name]
        if isinstance(n,bool) or not isinstance(n,(int,float)) or not math.isfinite(n):
            raise ValueError(name+' must be finite numeric')
        return max(lo,min(hi,n))

    def poll(self, now):
        if now-self.last_poll < .08:
            return []
        self.last_poll=now
        replies=[]
        try:
            stat=os.stat(self.path)
            if stat.st_size>16384: raise ValueError('control JSON too large')
            signature=(stat.st_mtime_ns,stat.st_size)
            # mtime/size alone can miss rapid same-length updates on Windows.
            # The bounded local document is cheap to read at this poll rate.
            with open(self.path,'r',encoding='utf-8-sig') as f: state=json.load(f)
            if not isinstance(state,dict) or state.get('schema') != 1:
                raise ValueError('unsupported control schema')
            speed=self.number(state,'speed_kmh',0,180)
            power=self.number(state,'power_percent',-100,100)
            time_seq=state.get('time_sync_seq',0)
            if type(time_seq) is not int or not 0<=time_seq<=2**64-1:
                raise ValueError('invalid time sync sequence')
            seq=state.get('key_seq',0);key=state.get('key_word',0)
            if type(seq) is not int or not 0<=seq<=2**64-1:raise ValueError('invalid key sequence')
            if type(key) is not int or not 0<=key<=65535:raise ValueError('invalid key word')
            bind_seq=state.get('tpms_bind_seq',0)
            if type(bind_seq) is not int or not 0<=bind_seq<=2**64-1:
                raise ValueError('invalid TPMS bind sequence')
            weather_seq=state.get('weather_seq',0)
            if type(weather_seq) is not int or not 0<=weather_seq<=2**64-1:
                raise ValueError('invalid weather sequence')
            weather_frame=None
            if self.last_weather_seq is not None and weather_seq>self.last_weather_seq:
                temp=state.get('weather_temperature_c',25)
                code=state.get('weather_code',1)
                if type(temp) is not int or not -50<=temp<=100 or type(code) is not int or not 0<=code<=255:
                    raise ValueError('invalid weather temperature/code')
                weather_frame=self.encode(9,0x23,0x67,0,bytes([1,2,2,1,code,3,1,temp+50]))
            custom_seq=state.get('custom_seq',0)
            if type(custom_seq) is not int or not 0<=custom_seq<=2**64-1:
                raise ValueError('invalid custom frame sequence')
            custom_frame=None
            if (self.last_custom_seq is not None and custom_seq>self.last_custom_seq):
                text=state.get('custom_frame','')
                if not isinstance(text,str) or len(text)>1600:
                    raise ValueError('custom frame must be bounded hex text')
                custom_frame=bytes.fromhex(text)
                if (len(custom_frame)<9 or custom_frame[:2]!=b'\x5a\xa5' or
                    len(custom_frame)!=custom_frame[2]+9):
                    raise ValueError('custom frame header/length mismatch')
                if custom_frame[3:5]!=bytes([1,0x23]) or custom_frame[5] not in (2,3):
                    raise ValueError('custom frames restricted to VCU->TFT control writes')
                if int.from_bytes(custom_frame[-2:],'little')!=(~sum(custom_frame[2:-2])&65535):
                    raise ValueError('custom frame checksum mismatch')
            # Validate the full new state before committing any fields.
            updates = {BY_NAME['current_speed']:round(speed*10),
                       BY_NAME['current_power']:round(power*10)}
            for name in ('low_beam','high_beam','auto_light','cruise_onoff','park_ready'):
                if name in state:
                    if type(state[name]) is not bool:
                        raise ValueError(name+' must be boolean')
                    updates[BY_NAME[name]]=int(state[name])
            if 'gear_state' in state:
                gear=state['gear_state']
                if type(gear) is not int or not 0<=gear<=15:
                    raise ValueError('gear_state must be a four-bit integer')
                updates[BY_NAME['gear_state']]=gear
            for name in ('battery_total','battery1_electric_quantity','battery2_electric_quantity','battery3_electric_quantity'):
                if name in state:
                    value=state[name]
                    if type(value) is not int or not 0<=value<=100:
                        raise ValueError(name+' must be an integer percentage')
                    updates[BY_NAME[name]]=value
            turn_word = None
            if 'turn_left' in state or 'turn_right' in state:
                left,right=state.get('turn_left',False),state.get('turn_right',False)
                if type(left) is not bool or type(right) is not bool:
                    raise ValueError('turn indicators must be boolean')
                turn_word=int(left) | (int(right)<<1)
            if 'throttle_percent' in state:
                # Host-side input only; no unverified CAN/UART mapping or fake
                # speed/power coupling is performed.
                self.number(state,'throttle_percent',0,100)
            self.values.update(updates)
            if self.last_time_seq is None:
                self.last_time_seq = time_seq
            elif time_seq > self.last_time_seq:
                self.time_sync_base = time.time()
                self.time_sync_monotonic = now
                self.last_time_seq = time_seq
                tm = time.localtime(self.time_sync_base)
                if 2000 <= tm.tm_year <= 2255:
                    # Direct AP clock write uses YY MM DD HH mm SS, while
                    # topic2 UI fields use LE24 ymd/hms integer encoding.
                    payload = bytes([tm.tm_year-2000,tm.tm_mon,tm.tm_mday,
                                     tm.tm_hour,tm.tm_min,tm.tm_sec])
                    replies.append(self.encode(1,0x23,3,0x3d,payload))
                    self.log('[offline clock] synced local time '+time.strftime('%Y-%m-%d %H:%M:%S',tm))
                else:
                    self.time_sync_base = None
                    self.log('[offline clock] local year outside firmware range')
            if turn_word is not None and turn_word != self.last_turn_word:
                replies.append(self.encode(1,0x23,3,0x60,turn_word.to_bytes(2,'little')))
                self.last_turn_word=turn_word
                self.log('[offline turn] left=%d right=%d' % (turn_word&1,(turn_word>>1)&1))
            # Physical current/voltage/temperature not mapped: no silent guesses.
            if self.last_key_seq is not None and seq>self.last_key_seq:
                replies.append(self.encode(1,0x23,3,0x61,key.to_bytes(2,'little')))
                self.log('[offline key] seq=%d word=0x%04x' % (seq,key))
            self.last_key_seq=seq if self.last_key_seq is None else max(seq,self.last_key_seq)
            if self.last_tpms_bind_seq is not None and bind_seq>self.last_tpms_bind_seq:
                replies += [self.encode(1,4,2,0x80,bytes.fromhex('123456789abc')),
                            self.encode(1,4,2,0x83,bytes.fromhex('22446688aacc'))]
                self.log('[offline TPMS] binding two simulated BLE sensor addresses via guest protocol')
            self.last_tpms_bind_seq=bind_seq if self.last_tpms_bind_seq is None else max(bind_seq,self.last_tpms_bind_seq)
            if custom_frame is not None:
                replies.append(custom_frame)
                self.log('[offline custom] accepted checksum-valid VCU control frame; guest recognition not assumed')
            self.last_custom_seq=custom_seq if self.last_custom_seq is None else max(custom_seq,self.last_custom_seq)
            if weather_frame is not None:
                replies.append(weather_frame)
                self.log('[offline weather] cloud-box packet sent; code=%d temperature=%dC' % (code,temp))
            self.last_weather_seq=weather_seq if self.last_weather_seq is None else max(weather_seq,self.last_weather_seq)
            self.signature=signature;self.ready=True;self.last_warning=None
        except (OSError,ValueError,KeyError,TypeError) as e:
            msg=str(e)
            if msg!=self.last_warning:self.log('[offline controls] '+msg);self.last_warning=msg
        return replies

    def tick(self, now=None):
        now=time.monotonic() if now is None else now
        replies=self.poll(now)
        if self.time_sync_base is not None:
            tm=time.localtime(self.time_sync_base + now-self.time_sync_monotonic)
            self.values[BY_NAME['current_time_ymd']]=((tm.tm_year-2000)<<16)|(tm.tm_mon<<8)|tm.tm_mday
            self.values[BY_NAME['current_time_hms']]=(tm.tm_hour<<16)|(tm.tm_min<<8)|tm.tm_sec
        # 10Hz offline test rate, intentionally independent of the uncalibrated
        # subscription period byte. No background writer competes for the UART.
        if self.ready and now-self.last_push>=.1:
            self.last_push=now
            for topic,fields in sorted(self.subscriptions.items()):
                replies.append(self.encode(1,0x23,3,0xfe,pack_topic(topic,fields,self.values)))
        return replies
