# ProVoice synthesizer driver for NVDA.
# Speech engine: portable C re-implementation of FirstByte ProVoice 4.3
# (Monologue for Windows), loaded from lib/x86/provoice.dll (32-bit NVDA)
# or lib/x64/provoice.dll (64-bit NVDA).  The voice and the pronunciation
# dictionary are built into the DLL.
# Compatible with NVDA 2023.1 (Python 3.7, 32-bit) through 2026.x (Python 3.13, 64-bit).

import ctypes
import os
import queue
import threading
import unicodedata
from collections import OrderedDict

import config
import nvwave
from logHandler import log
from synthDriverHandler import SynthDriver as BaseSynthDriver, VoiceInfo, synthIndexReached, synthDoneSpeaking
from speech.commands import (
	IndexCommand,
	CharacterModeCommand,
	BreakCommand,
	PitchCommand,
	RateCommand,
	VolumeCommand,
)

try:
	from autoSettingsUtils.driverSetting import BooleanDriverSetting, NumericDriverSetting
except ImportError:  # older NVDA
	from driverHandler import BooleanDriverSetting, NumericDriverSetting

try:
	import addonHandler
	addonHandler.initTranslation()
except Exception:
	pass
try:
	_
except NameError:
	def _(s):
		return s

SAMPLE_RATE = 11025
PVD_TRIM_LEADING = 0x01
PVD_TRIM_TRAILING = 0x02
PV_ERR_ABORTED = -5

AUDIO_CALLBACK = ctypes.CFUNCTYPE(
	ctypes.c_int, ctypes.c_void_p, ctypes.POINTER(ctypes.c_short), ctypes.c_int, ctypes.c_int)

_dll = None


def _loadDll():
	global _dll
	if _dll is not None:
		return _dll
	arch = "x64" if ctypes.sizeof(ctypes.c_void_p) == 8 else "x86"
	path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lib", arch, "provoice.dll")
	dll = ctypes.CDLL(path)
	dll.pvd_version.restype = ctypes.c_int
	dll.pvd_version.argtypes = []
	if dll.pvd_version() < 0x0200:
		raise RuntimeError("provoice.dll is too old")
	dll.pvd_open.restype = ctypes.c_void_p
	dll.pvd_open.argtypes = []
	dll.pvd_close.restype = None
	dll.pvd_close.argtypes = [ctypes.c_void_p]
	dll.pvd_abort.restype = None
	dll.pvd_abort.argtypes = [ctypes.c_void_p]
	dll.pvd_error_text.restype = ctypes.c_char_p
	dll.pvd_error_text.argtypes = [ctypes.c_int]
	dll.pvd_speak.restype = ctypes.c_int
	dll.pvd_speak.argtypes = [
		ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int,
		ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
		AUDIO_CALLBACK, ctypes.c_void_p,
		ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int), ctypes.c_int]
	_dll = dll
	return dll


def _outputDevice():
	try:
		return config.conf["audio"]["outputDevice"]
	except KeyError:
		return config.conf["speech"]["outputDevice"]


# characters the engine cannot read, mapped to ASCII
_PUNCT_MAP = {
	"‘": "'", "’": "'", "‚": "'", "‛": "'",
	"“": '"', "”": '"', "„": '"', "″": '"',
	"–": "-", "—": " - ", "―": " - ", "−": "-",
	"…": "...", " ": " ", " ": " ", " ": " ", " ": " ", " ": " ",
	"€": " euro ", "£": " pounds ", "¢": " cents ", "¥": " yen ",
	"°": " degrees ", "×": " times ", "÷": " divided by ", "±": " plus or minus ",
	"½": " one half ", "¼": " one quarter ", "¾": " three quarters ",
	"©": " copyright ", "®": " registered ",
	"ß": "ss", "æ": "ae", "Æ": "AE", "œ": "oe", "Œ": "OE",
	"ø": "o", "Ø": "O", "đ": "d", "Đ": "D", "ł": "l", "Ł": "L",
	"•": " ", "·": " ",
}


def _encodeText(text, allowEmbedded=False):
	"""Unicode -> ASCII bytes for the engine (accents dropped).  Unless
	allowEmbedded, "<<" and ">>" are split so that text cannot contain the
	engine's embedded control sequences (<<S9, <<~phonetics>> ...)."""
	out = []
	for ch in text:
		if ch in _PUNCT_MAP:
			out.append(_PUNCT_MAP[ch])
			continue
		o = ord(ch)
		if o < 0x20 or o == 0x7f:
			out.append(" ")
		elif o < 0x80:
			out.append(ch)
		else:
			base = "".join(c for c in unicodedata.normalize("NFKD", ch) if 0x20 <= ord(c) < 0x7f)
			out.append(base if base else " ")
	s = "".join(out)
	if not allowEmbedded:
		while "<<" in s:
			s = s.replace("<<", "< <")
		while ">>" in s:
			s = s.replace(">>", "> >")
	return s.encode("ascii", "replace")


def _spell(data):
	"""Character mode: the engine reads a lone capital letter as its name."""
	out = []
	for b in data.upper().split():
		out.extend(chr(c) for c in b)
	return " ".join(out).encode("ascii")


# ---------------------------------------------------------------------------
# value mappings between NVDA percentages and engine units (tenths of a step,
# 50 = the engine's default 5)

def _clamp(v, lo, hi):
	return lo if v < lo else hi if v > hi else v


def _rateToEngine(p):
	# 0..50 -> -30..50 (slower than the original's slowest), 50..100 -> 50..110
	p = _clamp(int(p), 0, 100)
	return -30 + p * 80 // 50 if p <= 50 else 50 + (p - 50) * 60 // 50


def _pitchToEngine(p):
	# 0..50 -> 10..50, 50..100 -> 50..150
	p = _clamp(int(p), 0, 100)
	return 10 + p * 40 // 50 if p <= 50 else 50 + (p - 50) * 2


def _inflectionToEngine(p):
	# 0 = monotone, 50 = the original intonation, 100 = three times the excursions
	p = _clamp(int(p), 0, 100)
	return p if p <= 50 else 50 + (p - 50) * 2


class _Segment(object):
	"""Text spoken as one utterance, with the indexes inside it."""
	def __init__(self, pitch, rate, volume, inflection, pauses, spell=False):
		self.pauses = pauses
		self.pitch = pitch
		self.rate = rate
		self.volume = volume
		self.inflection = inflection
		self.spell = spell
		self.text = b""
		self.offsets = []   # byte offsets of indexes inside the text
		self.indexes = []   # NVDA index numbers, same order
		self.trailing = []  # indexes after the last text


class _Job(object):
	"""One speak() call: a list of ('segment', _Segment), ('index', n) and
	('break', ms) items."""
	def __init__(self, items, generation):
		self.items = items
		self.generation = generation


class SynthDriver(BaseSynthDriver):
	name = "provoice"
	# Translators: name of the synthesizer in the synthesizer selection dialog
	description = _("ProVoice")

	supportedSettings = (
		BaseSynthDriver.VoiceSetting(),
		BaseSynthDriver.RateSetting(),
		BaseSynthDriver.PitchSetting(),
		BaseSynthDriver.InflectionSetting(),
		BaseSynthDriver.VolumeSetting(),
		# Translators: slider in the voice settings panel: length of the pauses
		# at commas and between sentences, in percent of the original
		NumericDriverSetting("pauses", _("Pa&use length"), availableInSettingsRing=True, defaultVal=100),
		# Translators: checkbox in the voice settings panel
		BooleanDriverSetting(
			"embeddedCommands", _("Allow &embedded commands"), availableInSettingsRing=True, defaultVal=False),
	)
	supportedCommands = {
		IndexCommand,
		CharacterModeCommand,
		BreakCommand,
		PitchCommand,
		RateCommand,
		VolumeCommand,
	}
	supportedNotifications = {synthIndexReached, synthDoneSpeaking}

	@classmethod
	def check(cls):
		try:
			_loadDll()
			return True
		except Exception:
			log.debugWarning("ProVoice engine DLL could not be loaded", exc_info=True)
			return False

	def __init__(self):
		super(SynthDriver, self).__init__()
		self._dll = _loadDll()
		self._handle = self._dll.pvd_open()
		if not self._handle:
			raise RuntimeError("pvd_open failed")
		self._rate = 50
		self._pitch = 50
		self._inflection = 50
		self._volume = 100
		self._embedded = False
		self._pauses = 100
		self._generation = 0                    # incremented by cancel()
		self._pending = None                    # last audio block not yet fed
		self._job = None
		self._marks = []
		self._marksDone = 0
		self._player = nvwave.WavePlayer(
			channels=1,
			samplesPerSec=SAMPLE_RATE,
			bitsPerSample=16,
			outputDevice=_outputDevice(),
		)
		self._queue = queue.Queue()
		self._callback = AUDIO_CALLBACK(self._onAudio)   # keep a reference
		self._thread = threading.Thread(target=self._worker, name="ProVoice speech")
		self._thread.daemon = True
		self._thread.start()

	def terminate(self):
		self.cancel()
		self._queue.put(None)
		self._thread.join(5)
		self._player.close()
		if not self._thread.is_alive() and self._handle:
			self._dll.pvd_close(self._handle)
			self._handle = None
		super(SynthDriver, self).terminate()

	# ------------------------------------------------------------------
	# speech

	def speak(self, speechSequence):
		pitch, rate, volume, inflection = self._pitch, self._rate, self._volume, self._inflection
		charMode = False
		items = []
		seg = None

		def closeSegment():
			if seg is not None:
				items.append(("segment", seg))
				items.extend(("index", i) for i in seg.trailing)

		for item in speechSequence:
			if isinstance(item, str):
				data = _encodeText(item, self._embedded)
				if not data.strip():
					continue
				if charMode:
					data = _spell(data)
				# a new utterance where character mode changes
				if seg is not None and seg.spell != charMode:
					closeSegment()
					seg = None
				if seg is None:
					seg = _Segment(pitch, rate, volume, inflection, self._pauses, charMode)
				# indexes so far become marks before this text
				if seg.text:
					seg.text += b" "
				for i in seg.trailing:
					seg.offsets.append(len(seg.text))
					seg.indexes.append(i)
				seg.trailing = []
				seg.text += data
			elif isinstance(item, IndexCommand):
				if seg is None:
					items.append(("index", item.index))
				else:
					seg.trailing.append(item.index)
			elif isinstance(item, CharacterModeCommand):
				charMode = item.state
			elif isinstance(item, BreakCommand):
				closeSegment()
				seg = None
				items.append(("break", item.time))
			elif isinstance(item, (PitchCommand, RateCommand, VolumeCommand)):
				newPitch, newRate, newVolume = pitch, rate, volume
				if isinstance(item, PitchCommand):
					newPitch = _clamp(int(item.newValue), 0, 100)
				elif isinstance(item, RateCommand):
					newRate = _clamp(int(item.newValue), 0, 100)
				else:
					newVolume = _clamp(int(item.newValue), 0, 100)
				if (newPitch, newRate, newVolume) != (pitch, rate, volume):
					# prosody changes need a new utterance
					closeSegment()
					seg = None
					pitch, rate, volume = newPitch, newRate, newVolume
		closeSegment()
		self._queue.put(_Job(items, self._generation))

	def cancel(self):
		self._generation += 1
		# drop jobs that have not started
		try:
			while True:
				job = self._queue.get_nowait()
				if job is None:
					self._queue.put(None)
					break
		except queue.Empty:
			pass
		if self._handle:
			self._dll.pvd_abort(self._handle)
		self._player.stop()

	def pause(self, switch):
		self._player.pause(switch)

	# ------------------------------------------------------------------
	# worker thread

	def _cancelled(self, job):
		return job.generation != self._generation

	def _notifyIndex(self, index):
		synthIndexReached.notify(synth=self, index=index)

	def _feedPending(self, onDone=None):
		data = self._pending
		self._pending = None
		if data is None:
			if onDone is None:
				return
			data = b"\0\0\0\0"            # two silent samples to carry the callback
		elif not data:
			if onDone is None:
				return
			data = b"\0\0\0\0"
		self._player.feed(data, onDone=onDone)

	def _feedIndex(self, index):
		self._feedPending(onDone=lambda index=index: self._notifyIndex(index))

	def _onAudio(self, user, samples, count, mark):
		try:
			return self._handleAudio(samples, count, mark)
		except Exception:
			log.error("ProVoice audio callback", exc_info=True)
			return 1

	def _handleAudio(self, samples, count, mark):
		job = self._job
		if self._cancelled(job):
			return 1
		if count > 0:
			data = ctypes.string_at(samples, count * 2)
			# keep one block back, so an index can be attached to its end
			self._feedPending()
			self._pending = data
		elif 0 <= mark < len(self._marks):
			# marks are reported in order, each once
			for index in self._marks[self._marksDone:mark + 1]:
				self._feedIndex(index)
			self._marksDone = max(self._marksDone, mark + 1)
		return 1 if self._cancelled(job) else 0

	def _speakSegment(self, job, seg):
		n = len(seg.indexes)
		offs = (ctypes.c_int * max(n, 1))(*seg.offsets)
		vals = (ctypes.c_int * max(n, 1))(*range(n))
		self._marks = seg.indexes
		self._marksDone = 0
		if self._cancelled(job):
			return
		text = seg.text
		rc = self._dll.pvd_speak(
			self._handle, text, PVD_TRIM_LEADING | PVD_TRIM_TRAILING,
			_rateToEngine(seg.rate), _pitchToEngine(seg.pitch), _inflectionToEngine(seg.inflection),
			seg.volume, seg.pauses, self._callback, None, offs, vals, n)
		if rc and rc != PV_ERR_ABORTED:
			log.debugWarning("ProVoice: %s" % self._dll.pvd_error_text(rc).decode("latin-1"))
		# indexes the engine never reported must still be, or say all stops
		if not self._cancelled(job):
			for index in self._marks[self._marksDone:]:
				self._feedIndex(index)
			self._marksDone = len(self._marks)

	def _worker(self):
		while True:
			job = self._queue.get()
			if job is None:
				break
			self._job = job
			self._pending = None
			try:
				for item in job.items:
					if self._cancelled(job):
						break
					kind = item[0]
					if kind == "segment":
						self._speakSegment(job, item[1])
					elif kind == "index":
						self._feedIndex(item[1])
					elif kind == "break":
						self._feedPending()
						self._pending = b"\0\0" * int(SAMPLE_RATE * item[1] / 1000)
				if not self._cancelled(job):
					self._feedPending()
					self._player.idle()
				self._pending = None
				if not self._cancelled(job):
					synthDoneSpeaking.notify(synth=self)
			except Exception:
				log.error("ProVoice speech thread", exc_info=True)

	# ------------------------------------------------------------------
	# settings

	def _getAvailableVoices(self):
		# Translators: name of the (only) ProVoice voice
		return OrderedDict([("provoice", VoiceInfo("provoice", _("ProVoice male"), "en_US"))])

	def _get_voice(self):
		return "provoice"

	def _set_voice(self, value):
		pass

	def _get_rate(self):
		return self._rate

	def _set_rate(self, value):
		self._rate = _clamp(int(value), 0, 100)

	def _get_pitch(self):
		return self._pitch

	def _set_pitch(self, value):
		self._pitch = _clamp(int(value), 0, 100)

	def _get_inflection(self):
		return self._inflection

	def _set_inflection(self, value):
		self._inflection = _clamp(int(value), 0, 100)

	def _get_volume(self):
		return self._volume

	def _set_volume(self, value):
		self._volume = _clamp(int(value), 0, 100)

	def _get_pauses(self):
		return self._pauses

	def _set_pauses(self, value):
		self._pauses = _clamp(int(value), 0, 100)

	def _get_embeddedCommands(self):
		return self._embedded

	def _set_embeddedCommands(self, value):
		self._embedded = bool(value)
