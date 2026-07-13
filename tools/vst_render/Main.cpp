// vst_render — headless JUCE console app that renders a MIDI file through a VST3
// instrument plugin into a WAV. The VST analogue of bin/sfizz_render: it is the
// "vst" engine's offline synth, shelled out to from synthesizer.py. No GUI, no
// audio device — load plugin -> (optionally restore saved state) -> feed MIDI ->
// write stereo WAV.
//
//   vst_render --vst <plugin.vst3> [--state <file>] --midi <in.mid> --wav <out.wav>
//              [-s <samplerate>] [-b <blocksize>] [--tail <seconds>]
//
// Exit code is non-zero on any failure so the Python caller falls back to the
// sfz/sf2 path (synthesizer.py::synthesize_midi_to_wav).

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors_headless/juce_audio_processors_headless.h>
#include <juce_events/juce_events.h>

#include <cstring>
#include <iostream>

namespace
{
    struct Args
    {
        juce::String vst, state, preset, midi, wav;
        double sampleRate = 44100.0;
        int    blockSize  = 512;
        double tailSeconds = 3.0;   // render past the last event for release/reverb tails
    };

    [[noreturn]] void fail (const juce::String& msg)
    {
        std::cerr << "vst_render: " << msg << std::endl;
        std::exit (1);
    }

    Args parseArgs (int argc, char** argv)
    {
        Args a;
        auto next = [&] (int& i) -> juce::String
        {
            if (i + 1 >= argc) fail ("missing value for " + juce::String (argv[i]));
            return juce::String::fromUTF8 (argv[++i]);
        };

        for (int i = 1; i < argc; ++i)
        {
            juce::String k (argv[i]);
            if      (k == "--vst")    a.vst    = next (i);
            else if (k == "--state")  a.state  = next (i);
            else if (k == "--preset") a.preset = next (i);
            else if (k == "--midi")   a.midi   = next (i);
            else if (k == "--wav")   a.wav   = next (i);
            else if (k == "-s" || k == "--samplerate") a.sampleRate = next (i).getDoubleValue();
            else if (k == "-b" || k == "--blocksize")  a.blockSize  = next (i).getIntValue();
            else if (k == "--tail") a.tailSeconds = next (i).getDoubleValue();
            else fail ("unknown argument: " + k);
        }

        if (a.vst.isEmpty())  fail ("--vst is required");
        if (a.midi.isEmpty()) fail ("--midi is required");
        if (a.wav.isEmpty())  fail ("--wav is required");
        if (a.sampleRate < 8000.0) a.sampleRate = 44100.0;
        if (a.blockSize  < 16)     a.blockSize  = 512;
        return a;
    }

    // Flatten every track of a MIDI file into one time-sorted sequence whose
    // timestamps are in seconds.
    juce::MidiMessageSequence loadMidiSeconds (const juce::File& file)
    {
        juce::FileInputStream in (file);
        if (! in.openedOk()) fail ("could not open MIDI file: " + file.getFullPathName());

        juce::MidiFile mf;
        if (! mf.readFrom (in)) fail ("could not parse MIDI file: " + file.getFullPathName());
        mf.convertTimestampTicksToSeconds();

        juce::MidiMessageSequence merged;
        for (int t = 0; t < mf.getNumTracks(); ++t)
            if (auto* track = mf.getTrack (t))
                merged.addSequence (*track, 0.0, 0.0, 1.0e9);

        merged.updateMatchedPairs();
        return merged;
    }
}

int main (int argc, char** argv)
{
    const Args args = parseArgs (argc, argv);

    // Spins up the MessageManager that plugin formats need, even though we never
    // open a window (declared in juce_events).
    juce::ScopedJuceInitialiser_GUI juceInit;

    // --- locate + instantiate the VST3 -------------------------------------
    juce::AudioPluginFormatManager formats;
    juce::addHeadlessDefaultFormatsToManager (formats);   // adds VST3 (JUCE_PLUGINHOST_VST3=1)

    juce::VST3PluginFormatHeadless vst3;
    juce::OwnedArray<juce::PluginDescription> descs;
    vst3.findAllTypesForFile (descs, args.vst);
    if (descs.isEmpty())
        fail ("no VST3 plugin found at: " + args.vst);

    juce::String err;
    std::unique_ptr<juce::AudioPluginInstance> plugin (
        formats.createPluginInstance (*descs[0], args.sampleRate, args.blockSize, err));
    if (plugin == nullptr)
        fail ("could not instantiate plugin: " + err);

    // Restore the saved plugin state (e.g. which Decent Sampler library to load)
    // BEFORE prepareToPlay so the instrument is fully configured when we render.
    // --state = a raw captured VST3 state blob; --preset = a native preset file
    // (.fxp/.vstpreset), FXP-unwrapped here. They are mutually exclusive in use.
    if (args.state.isNotEmpty())
    {
        juce::File stateFile (args.state);
        juce::MemoryBlock blob;
        if (! stateFile.existsAsFile() || ! stateFile.loadFileAsData (blob))
            fail ("could not read --state file: " + args.state);
        plugin->setStateInformation (blob.getData(), (int) blob.getSize());
    }
    else if (args.preset.isNotEmpty())
    {
        // Apply a native preset/state file verbatim as VST3 state. Works for
        // plugins whose preset format IS their state; note that plugins which
        // restore patches via their editor/message thread (e.g. Surge XT) will
        // ignore this headlessly and keep their default patch.
        juce::File presetFile (args.preset);
        juce::MemoryBlock raw;
        if (! presetFile.existsAsFile() || ! presetFile.loadFileAsData (raw))
            fail ("could not read --preset file: " + args.preset);
        plugin->setStateInformation (raw.getData(), (int) raw.getSize());
    }

    // Synth: no audio inputs, stereo out.
    plugin->setPlayConfigDetails (0, 2, args.sampleRate, args.blockSize);
    plugin->prepareToPlay (args.sampleRate, args.blockSize);
    plugin->setNonRealtime (true);

    // --- render ------------------------------------------------------------
    const juce::MidiMessageSequence seq = loadMidiSeconds (juce::File (args.midi));
    const double endTime    = seq.getEndTime();                 // seconds
    const juce::int64 total = (juce::int64) ((endTime + args.tailSeconds) * args.sampleRate) + 1;

    const int outChans = juce::jmax (2, plugin->getTotalNumOutputChannels());
    juce::AudioBuffer<float> render (2, (int) total);
    render.clear();
    juce::AudioBuffer<float> block (outChans, args.blockSize);

    // Warm-up: some plugins (e.g. Surge XT) load a restored patch *asynchronously*
    // — setStateInformation only enqueues it, and the load completes over the first
    // few processBlock calls. Pump silent blocks (and the message loop) first so the
    // patch is fully live before any note plays at sample 0.
    {
        juce::MidiBuffer noMidi;
        const int warmBlocks = juce::jmax (8, (int) (args.sampleRate * 0.25 / args.blockSize));
        for (int i = 0; i < warmBlocks; ++i)
        {
            block.clear();
            juce::AudioBuffer<float> warm (block.getArrayOfWritePointers(), outChans, args.blockSize);
            plugin->processBlock (warm, noMidi);
        }
    }

    int eventIdx = 0;
    for (juce::int64 startSample = 0; startSample < total; startSample += args.blockSize)
    {
        const int n = (int) juce::jmin ((juce::int64) args.blockSize, total - startSample);
        const double blockStart = startSample / args.sampleRate;
        const double blockEnd    = (startSample + n) / args.sampleRate;

        juce::MidiBuffer midi;
        for (; eventIdx < seq.getNumEvents(); ++eventIdx)
        {
            auto* ev = seq.getEventPointer (eventIdx);
            const double t = ev->message.getTimeStamp();
            if (t >= blockEnd) break;
            int pos = (int) ((t - blockStart) * args.sampleRate);
            pos = juce::jlimit (0, n - 1, pos);
            midi.addEvent (ev->message, pos);
        }

        block.clear();
        juce::AudioBuffer<float> proc (block.getArrayOfWritePointers(), outChans, n);
        plugin->processBlock (proc, midi);

        for (int ch = 0; ch < 2; ++ch)
        {
            const int src = juce::jmin (ch, outChans - 1);   // mono plugin -> duplicate ch0
            render.copyFrom (ch, (int) startSample, proc, src, 0, n);
        }
    }

    plugin->releaseResources();

    // --- write WAV ---------------------------------------------------------
    juce::File outFile (args.wav);
    outFile.deleteFile();
    if (auto parent = outFile.getParentDirectory(); ! parent.exists())
        parent.createDirectory();

    std::unique_ptr<juce::OutputStream> stream (outFile.createOutputStream());
    if (stream == nullptr)
        fail ("could not open output WAV for writing: " + args.wav);

    juce::WavAudioFormat wav;
    // Raw-pointer overload: the writer takes ownership of the stream on success;
    // on failure the stream is left intact (we exit immediately anyway).
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wav.createWriterFor (stream.get(), args.sampleRate, 2, 16, {}, 0));
    if (writer == nullptr)
        fail ("could not create WAV writer");
    stream.release();   // ownership transferred to the writer

    if (! writer->writeFromAudioSampleBuffer (render, 0, render.getNumSamples()))
        fail ("failed while writing WAV samples");

    writer.reset();   // flush + close
    return 0;
}
