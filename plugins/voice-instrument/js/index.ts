/**
 * Voice Instrument, JS side.
 *
 * A button in the call controls bar opens a Discord-styled sheet where you pick
 * piano / guitar / drums, play notes (they're mixed into your mic in real time), and
 * shape how "real" it sounds: distance, room and microphone amount.
 *
 * The native side (Kotlin + C) owns the synth, the OpenSL mic hook and the settings;
 * this sheet reads its state and calls it through the Valenced bridge.
 */

import { ActionSheetActionCreators, ToastActionCreators } from '@valenced/discord/actions'
import { Design } from '@valenced/discord/design'
import { getModuleWithImportedPath } from '@valenced/discord/utils/modules/finders'
import { BottomSheet } from '@valenced/externals/gorhom'
import { callNativeMethodSync } from '@valenced/modules/native'
import { after, instead } from '@valenced/patcher'
import { React, ReactNative } from '@valenced/react'

const ID = 'voidvo.voiceinstrument'
const h = React.createElement as any
const D: any = Design

// ------------------------------------------------------------------ bridge

type InstState = {
	instrument: number
	distance: number
	room: number
	mic: number
	volume: number
	monitor: boolean
	inCall: boolean
	native: string
	activeVoices: number
}

const call = (name: string, args: any[] = []): any => {
	try {
		return callNativeMethodSync(`${ID}.${name}` as any, args as any)
	} catch (e) {
		console.log(`[VoiceInstrument] ${name} failed: ${e}`)
		return ''
	}
}

function readState(): InstState | null {
	try {
		return JSON.parse(call('state'))
	} catch {
		return null
	}
}

function useInst(): [InstState | null, () => void] {
	const [s, set] = React.useState(readState)
	const refresh = React.useCallback(() => set(readState()), [])
	React.useEffect(() => {
		const t = setInterval(refresh, 400)
		return () => clearInterval(t)
	}, [refresh])
	return [s, refresh]
}

function toast(text: string) {
	try {
		;(ToastActionCreators as any).open('voice-instrument-toast', { text })
	} catch {}
}

const open = (component: any, key: string) =>
	(ActionSheetActionCreators as any).openLazy(Promise.resolve({ default: component }), key, {}, 'stack')

// ------------------------------------------------------------------ shared bits

function SliderCard(props: {
	label: string
	valueText: string
	value: number
	min: number
	max: number
	step: number
	onChange: (v: number) => void
}) {
	return h(
		D.Card,
		null,
		h(
			ReactNative.View,
			{ style: { flexDirection: 'row', justifyContent: 'space-between', alignItems: 'center' } },
			h(D.Text, { variant: 'text-md/medium' }, props.label),
			h(D.Text, { variant: 'text-md/normal', color: 'text-muted' }, props.valueText),
		),
		h(
			ReactNative.View,
			{ style: { marginTop: 12, height: 36, justifyContent: 'center' } },
			h(D.Slider, {
				value: props.value,
				minimumValue: props.min,
				maximumValue: props.max,
				step: props.step,
				onValueChange: props.onChange,
			}),
		),
	)
}

const Sheet = (title: string, subtitle: string | undefined, ...children: any[]) => {
	const Scroll: any = (BottomSheet as any)?.BottomSheetScrollView ?? ReactNative.ScrollView
	return h(
		D.ActionSheet,
		{ scrollable: true, startExpanded: true },
		h(
			Scroll,
			{ contentContainerStyle: { paddingBottom: 48 }, showsVerticalScrollIndicator: false },
			h(D.BottomSheetTitleHeader, { title, subtitle }),
			h(D.Stack, { spacing: 16 }, ...children),
		),
	)
}

// ------------------------------------------------------------------ notes

// C major-ish one-octave keyboard (valid for any octave shift).
const WHITE = [
	{ semitone: 0, label: 'C' },
	{ semitone: 2, label: 'D' },
	{ semitone: 4, label: 'E' },
	{ semitone: 5, label: 'F' },
	{ semitone: 7, label: 'G' },
	{ semitone: 9, label: 'A' },
	{ semitone: 11, label: 'B' },
]
// black keys sit between the white keys: index = boundary before which white key.
const BLACK = [
	{ semitone: 1, after: 0 },
	{ semitone: 3, after: 1 },
	{ semitone: 6, after: 3 },
	{ semitone: 8, after: 4 },
	{ semitone: 10, after: 5 },
]

const NOTE_NAMES = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B']
const noteLabel = (midi: number) => `${NOTE_NAMES[((midi % 12) + 12) % 12]}${Math.floor(midi / 12) - 1}`

const DRUM_PADS: Array<{ midi: number; label: string }> = [
	{ midi: 36, label: 'Kick' },
	{ midi: 38, label: 'Snare' },
	{ midi: 39, label: 'Clap' },
	{ midi: 42, label: 'Hi-hat' },
	{ midi: 46, label: 'Open hat' },
	{ midi: 45, label: 'Tom' },
	{ midi: 49, label: 'Crash' },
]

// ------------------------------------------------------------------ sheets

function MainSheet() {
	const [s, refresh] = useInst()
	const [octave, setOctave] = React.useState(4) // C4 = midi 60
	if (!s) return Sheet('Voice Instrument', 'Not ready yet. Join a call and try again.')

	const setInst = (n: number) => {
		call('set', ['instrument', n])
		refresh()
	}
	const play = (on: boolean, midi: number, vel = 0.85) => {
		call('note', [on, s.instrument, midi, vel])
	}

	const instRow = (id: number, label: string) =>
		h(
			ReactNative.Pressable,
			{
				key: `inst-${id}`,
				onPress: () => setInst(id),
				style: {
					flex: 1,
					paddingVertical: 10,
					borderRadius: 8,
					alignItems: 'center',
					backgroundColor: s.instrument === id ? '#5865f2' : 'rgba(255,255,255,0.08)',
				},
			},
			h(D.Text, { variant: 'text-md/medium', color: s.instrument === id ? 'text-strong' : 'text-muted' }, label),
		)

	const key = (on: boolean, midi: number) => ({
		onPressIn: () => play(true, midi),
		onPressOut: () => play(false, midi),
		accessibilityRole: 'button',
		accessibilityLabel: noteLabel(midi),
	})

	const base = octave * 12 + 12 // C{octave}
	const isDrum = s.instrument === 2

	const keyboard = isDrum
		? h(
				ReactNative.View,
				{ style: { flexDirection: 'row', flexWrap: 'wrap', gap: 8 } },
				DRUM_PADS.map(p =>
					h(
						ReactNative.Pressable,
						{
							key: `pad-${p.midi}`,
							onPressIn: () => play(true, p.midi, 1),
							accessibilityRole: 'button',
							style: {
								width: '30%',
								minWidth: 72,
								paddingVertical: 16,
								borderRadius: 10,
								backgroundColor: 'rgba(88,101,242,0.25)',
								alignItems: 'center',
							},
						},
						h(D.Text, { variant: 'text-md/medium' }, p.label),
					),
				),
			)
		: h(
				ReactNative.View,
				{ style: { flexDirection: 'column', gap: 8 } },
				// white keys
				h(
					ReactNative.View,
					{ style: { flexDirection: 'row', gap: 4 } },
					WHITE.map(w =>
						h(
							ReactNative.Pressable,
							{
								...key(true, base + w.semitone),
								style: { flex: 1, height: 110, borderRadius: 8, backgroundColor: '#ffffff', alignItems: 'center', justifyContent: 'flex-end', paddingBottom: 8 },
							},
							h(D.Text, { variant: 'text-sm/medium', style: { color: '#23272a' } }, w.label),
						),
					),
				),
				// black keys drawn as a row of narrower dark buttons
				h(
					ReactNative.View,
					{ style: { flexDirection: 'row', gap: 4, justifyContent: 'center' } },
					BLACK.map(b =>
						h(
							ReactNative.Pressable,
							{
								...key(true, base + b.semitone),
								style: { width: '11%', height: 64, borderRadius: 6, backgroundColor: '#1e1f22', borderWidth: 1, borderColor: 'rgba(255,255,255,0.1)' },
							},
						),
					),
				),
			)

	return Sheet(
		'Voice Instrument',
		s.inCall ? 'Playing goes into the call' : 'Join a voice call to play',
		h(
			ReactNative.View,
			{ style: { flexDirection: 'row', gap: 8 } },
			instRow(0, 'Piano'),
			instRow(1, 'Guitar'),
			instRow(2, 'Drums'),
		),
		keyboard,
		h(
			ReactNative.View,
			{ style: { flexDirection: 'row', alignItems: 'center', justifyContent: 'space-between' } },
			h(D.Text, { variant: 'text-sm/normal', color: 'text-muted' }, `Octave ${octave}`),
			h(
				ReactNative.View,
				{ style: { flexDirection: 'row', gap: 8 } },
				h(
					ReactNative.Pressable,
					{ onPress: () => setOctave(octave > 2 ? octave - 1 : 2), style: { paddingHorizontal: 14, paddingVertical: 6, borderRadius: 6, backgroundColor: 'rgba(255,255,255,0.08)' } },
					h(D.Text, { variant: 'text-sm/medium' }, '−'),
				),
				h(
					ReactNative.Pressable,
					{ onPress: () => setOctave(octave < 6 ? octave + 1 : 6), style: { paddingHorizontal: 14, paddingVertical: 6, borderRadius: 6, backgroundColor: 'rgba(255,255,255,0.08)' } },
					h(D.Text, { variant: 'text-sm/medium' }, '+'),
				),
			),
		),
		h(D.Text, { variant: 'heading-sm/medium' }, 'Sound like it is real'),
		h(
			ReactNative.View,
			{ style: { gap: 10 } },
			h(SliderCard, {
				label: 'Distance',
				valueText: `${Math.round(s.distance * 100)}%`,
				value: Math.round(s.distance * 100),
				min: 0,
				max: 100,
				step: 1,
				onChange: (v: number) => {
					call('set', ['distance', v / 100])
					refresh()
				},
			}),
			h(SliderCard, {
				label: 'Room',
				valueText: `${Math.round(s.room * 100)}%`,
				value: Math.round(s.room * 100),
				min: 0,
				max: 100,
				step: 1,
				onChange: (v: number) => {
					call('set', ['room', v / 100])
					refresh()
				},
			}),
			h(SliderCard, {
				label: 'Microphone',
				valueText: `${Math.round(s.mic * 100)}%`,
				value: Math.round(s.mic * 100),
				min: 0,
				max: 100,
				step: 1,
				onChange: (v: number) => {
					call('set', ['mic', v / 100])
					refresh()
				},
			}),
			h(SliderCard, {
				label: 'Volume',
				valueText: `${Math.round(s.volume * 100)}%`,
				value: Math.round(s.volume * 100),
				min: 0,
				max: 150,
				step: 5,
				onChange: (v: number) => {
					call('set', ['volume', v / 100])
					refresh()
				},
			}),
		),
		h(
			D.TableRowGroup,
			null,
			h(D.TableSwitchRow, {
				label: 'Hear yourself',
				subLabel: 'Plays your instrument in your headphones',
				value: s.monitor,
				onValueChange: (on: boolean) => {
					const err = call('set', ['monitor', on])
					if (err) toast(err)
					refresh()
				},
			}),
		),
		h(D.Button, {
			text: 'Stop all notes',
			variant: 'secondary',
			onPress: () => {
				call('allOff')
				refresh()
			},
		}),
	)
}

// ------------------------------------------------------------------ call bar button

const HOOK_PATH = 'modules/voice_panel/native/controls/useControlsButtons.tsx'
const SOUNDBOARD_PATH = 'modules/voice_panel/native/controls/buttons/VoicePanelSoundboardButton.tsx'
const OUR_KEY = 'connected-voiceinstrument'

const cleanups: Array<() => unknown> = []
let soundboardExports: any

const openMain = () => open(MainSheet, 'voice-instrument')

/** Adds our button before "disconnect" and spreads the row evenly over the same width. */
function addButton(list: any) {
	if (!Array.isArray(list)) return list
	const soundboard = list.find(b => b?.key === 'connected-soundboard')
	if (!soundboard || list.some(b => b?.key === OUR_KEY)) return list
	const ours = {
		...soundboard,
		key: OUR_KEY,
		render: (...args: any[]) => {
			const el: any = soundboard.render(...args)
			if (!React.isValidElement(el)) return el
			const type: any = (el as any).type
			const isSoundboard = type === soundboardExports?.default || type?.name === 'SoundboardButton'
			return isSoundboard ? React.cloneElement(el, { viInstrument: true }) : restyle(el)
		},
	}
	const out = [...list]
	const hangup = out.findIndex(b => b?.key === 'connected-disconnect')
	out.splice(hangup < 0 ? out.length : hangup, 0, ours)
	const xs = list.map(b => b.x).filter((x: any) => typeof x === 'number')
	if (xs.length === list.length) {
		const min = Math.min(...xs)
		const max = Math.max(...xs)
		for (let i = 0; i < out.length; i++) out[i] = { ...out[i], x: min + ((max - min) * i) / (out.length - 1) }
	}
	return out
}

/** A little piano keyboard icon, at Discord's 24px call-bar icon size. */
function KeysIcon({ color }: { color: string }) {
	const box = (style: object) =>
		h(ReactNative.View, { style: { position: 'absolute', backgroundColor: color, ...style } })
	const dark = (style: object) =>
		h(ReactNative.View, { style: { position: 'absolute', backgroundColor: '#2b2d31', ...style } })
	// 24x24: white body with three black keys over it
	return h(
		ReactNative.View,
		{ style: { width: 24, height: 24 } },
		box({ left: 2, top: 5, width: 20, height: 14, borderRadius: 3 }),
		dark({ left: 5.5, top: 5, width: 2.4, height: 8 }),
		dark({ left: 10.5, top: 5, width: 2.4, height: 8 }),
		dark({ left: 15.5, top: 5, width: 2.4, height: 8 }),
	)
}

/** Turns a rendered Soundboard button into the instrument button: our icon, label and action. */
function restyle(result: any) {
	if (!React.isValidElement(result)) return result
	const kids = React.Children.toArray((result.props as any).children)
	const newKids = kids.map((kid: any, i: number) => {
		if (i !== kids.length - 1 || !React.isValidElement(kid)) return kid
		const iconEl: any = React.Children.toArray((kid.props as any).children)[0]
		const color = iconEl?.props?.color ?? '#dcdcdf'
		return React.cloneElement(kid as any, {}, h(KeysIcon, { color }))
	})
	return React.cloneElement(
		result as any,
		{ onPress: openMain, accessibilityLabel: 'Voice instrument', accessibilityHint: 'Opens the piano, guitar and drums sheet' },
		...newKids,
	)
}

export default plugin({
	start() {
		cleanups.push(
			getModuleWithImportedPath(HOOK_PATH, (exports: any) => {
				cleanups.push(after(exports, 'default', addButton))
			}) as unknown as () => unknown,
		)
		cleanups.push(
			getModuleWithImportedPath(SOUNDBOARD_PATH, (exports: any) => {
				soundboardExports = exports
				cleanups.push(
					instead(exports, 'default', function (this: any, args: any[], original: any) {
						const result = original.apply(this, args)
						return args?.[0]?.viInstrument ? restyle(result) : result
					}),
				)
			}) as unknown as () => unknown,
		)
	},
	stop() {
		for (const c of cleanups.splice(0)) {
			try {
				c()
			} catch {}
		}
		try {
			ActionSheetActionCreators.hideActionSheet('voice-instrument')
		} catch {}
	},
})

declare module '@valenced/modules/native' {
	export interface NativeMethods {
		'voidvo.voiceinstrument.state': [args: [], returnValue: string]
		'voidvo.voiceinstrument.set': [args: [what: string, value: number | boolean], returnValue: string]
		'voidvo.voiceinstrument.note': [args: [on: boolean, instrument: number, midi: number, velocity: number], returnValue: string]
		'voidvo.voiceinstrument.allOff': [args: [], returnValue: string]
		'voidvo.voiceinstrument.status': [args: [], returnValue: Record<string, unknown>]
	}
}
