"""Instrument feature — the catalog of renderable instruments and the
resolve_* lookups the rest of the pipeline uses to route a UI instrument
name to its render engine, soundfont/SFZ/VST file, program, key range,
wet profile, and FX."""

from .resolvers import (
    resolve_engine,
    resolve_fx,
    resolve_instrument_file,
    resolve_keyrange,
    resolve_plugin,
    resolve_plugin_state,
    resolve_program,
    resolve_soundfont,
    resolve_wet_profile,
)
