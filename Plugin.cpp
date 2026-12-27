#include <juce_audio_utils/juce_audio_utils.h>
#include <cmath>
#include <vector>
#include <BinaryData.h>

class VozAMidi : public juce::AudioProcessor, private juce::Timer
{
public:
    // Todo esto se usa solo desde la interfaz
    struct Note { int note; double start, end; };
    std::vector<Note> notes, take;
    bool recording = false, showTake = false;
    double recStart = 0;
    std::atomic<float> level { -100.0f }, hz { 0.0f };
    std::atomic<int> current { -1 };
    juce::AudioProcessorValueTreeState& state() { return params; }
    double now() const { return (double) clock.load() / sampleRate; }

    void toggleRecord()
    {
        timerCallback();
        if (! recording) { showTake = false; notes.clear(); recStart = now(); recording = true; return; }
        recording = false;
        showTake = true;
        take = notes;
        for (auto& n : take)
        {
            if (n.end < 0) n.end = now();
            n.start = juce::jmax (0.0, n.start - recStart);
            n.end = juce::jmax (n.start, n.end - recStart);
        }
    }

    // Analiza un archivo de audio y deja sus notas listas para exportar
    bool importAudio (const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr || recording) return false;

        VozAMidi temp;  // analizador aparte: no interfiere con el audio en vivo
        juce::MemoryBlock settings;
        getStateInformation (settings);
        temp.setStateInformation (settings.getData(), (int) settings.getSize());
        temp.setPlayConfigDetails (2, 2, reader->sampleRate, 512);
        temp.prepareToPlay (reader->sampleRate, 512);
        temp.toggleRecord();

        juce::AudioBuffer<float> block (2, 512);
        juce::MidiBuffer midi;
        const auto length = reader->lengthInSamples;
        for (juce::int64 pos = 0; pos < length + (juce::int64) reader->sampleRate; pos += 512)
        {
            block.clear();  // el segundo extra de silencio cierra la ultima nota
            if (pos < length)
                reader->read (&block, 0, (int) juce::jmin ((juce::int64) 512, length - pos), pos, true, true);
            temp.processBlock (block, midi);
            temp.timerCallback();
        }
        temp.toggleRecord();
        take = temp.take;
        showTake = true;
        return true;
    }

    void saveMidi (const juce::File& file) const
    {
        juce::MidiMessageSequence seq;
        seq.addEvent (juce::MidiMessage::tempoMetaEvent (500000));  // 120 BPM
        for (auto& n : take)
        {
            seq.addEvent (juce::MidiMessage::noteOn (1, n.note, (juce::uint8) 100), n.start * 1920.0);
            seq.addEvent (juce::MidiMessage::noteOff (1, n.note), n.end * 1920.0);
        }
        juce::MidiFile midiFile;
        midiFile.setTicksPerQuarterNote (960);
        midiFile.addTrack (seq);
        file.deleteFile();
        if (auto out = file.createOutputStream()) midiFile.writeTo (*out);
    }

    VozAMidi()
        : AudioProcessor (BusesProperties()
              .withInput  ("Entrada", juce::AudioChannelSet::stereo(), true)
              .withOutput ("Salida",  juce::AudioChannelSet::stereo(), true)),
          params (*this, nullptr, "PARAMS", {
              std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "gate", 1 },
                  "Volumen minimo (dB)", -70.0f, -10.0f, -40.0f),
              std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "clar", 1 },
                  "Exigencia de afinacion", 0.05f, 0.40f, 0.15f) })
    { startTimerHz (30); }

    void prepareToPlay (double sr, int) override
    {
        sampleRate = sr;
        tauMax = (int) (sr / 70.0);    // nota mas grave: 70 Hz
        tauMin = (int) (sr / 1000.0);  // nota mas aguda: 1000 Hz
        buffer.assign ((size_t) tauMax * 2, 0.0f);
        diff.assign ((size_t) tauMax + 1, 1.0f);
        filled = 0;
        candidate = -1;
        count = 0;
    }

    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        midi.clear();
        const int channels = getTotalNumInputChannels();
        if (channels == 0) return;

        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            float x = 0.0f;
            for (int c = 0; c < channels; ++c) x += audio.getSample (c, i);
            buffer[(size_t) filled++] = x / (float) channels;

            if (filled == (int) buffer.size())
            {
                update (detectNote(), midi, i);
                const int hop = 256;
                std::copy (buffer.begin() + hop, buffer.end(), buffer.begin());
                filled -= hop;
            }
        }
        clock += audio.getNumSamples();
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Voz a MIDI"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary (*xml, data);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size))
            params.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    // Algoritmo YIN: devuelve la nota MIDI, o -1 si no hay voz clara
    int detectNote()
    {
        const int w = tauMax;
        float energy = 0.0f;
        for (int i = 0; i < w; ++i) energy += buffer[(size_t) i] * buffer[(size_t) i];
        const float db = juce::Decibels::gainToDecibels (std::sqrt (energy / (float) w));
        level = db;
        if (db < params.getRawParameterValue ("gate")->load()) return -1;

        float sum = 0.0f;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            float d = 0.0f;
            for (int i = 0; i < w; ++i)
            {
                const float delta = buffer[(size_t) i] - buffer[(size_t) (i + tau)];
                d += delta * delta;
            }
            sum += d;
            diff[(size_t) tau] = sum > 0.0f ? d * (float) tau / sum : 1.0f;
        }

        const float threshold = params.getRawParameterValue ("clar")->load();
        for (int tau = tauMin; tau < tauMax; ++tau)
        {
            if (diff[(size_t) tau] >= threshold) continue;
            while (tau + 1 < tauMax && diff[(size_t) tau + 1] < diff[(size_t) tau]) ++tau;

            const float a = diff[(size_t) tau - 1], b = diff[(size_t) tau], c = diff[(size_t) tau + 1];
            const float den = a - 2.0f * b + c;
            const double period = tau + (den != 0.0f ? 0.5 * (a - c) / den : 0.0);
            hz = (float) (sampleRate / period);
            return (int) std::lround (69.0 + 12.0 * std::log2 (sampleRate / period / 440.0));
        }
        return -1;
    }

    // Cambia de nota solo si la lectura se repite 3 veces (evita notas fantasma)
    void update (int note, juce::MidiBuffer& midi, int position)
    {
        count = (note == candidate) ? count + 1 : 1;
        candidate = note;
        if (count < 3 || note == playing) return;

        if (playing >= 0) midi.addEvent (juce::MidiMessage::noteOff (1, playing), position);
        if (note >= 0)    midi.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), position);
        playing = note;
        current = note;

        const auto scope = fifo.write (1);
        if (scope.blockSize1 > 0)
            events[(size_t) scope.startIndex1] = { note, (double) (clock.load() + position) / sampleRate };
    }

    struct Event { int note; double time; };

    void timerCallback() override
    {
        fifo.read (fifo.getNumReady()).forEach ([this] (int i)
        {
            const auto e = events[(size_t) i];
            if (! notes.empty() && notes.back().end < 0) notes.back().end = e.time;
            if (e.note >= 0) notes.push_back ({ e.note, e.time, -1.0 });
        });
        while (! recording && ! notes.empty() && notes.front().end >= 0 && notes.front().end < now() - 8.0)
            notes.erase (notes.begin());
    }

    juce::AbstractFifo fifo { 512 };
    std::array<Event, 512> events {};
    std::atomic<juce::int64> clock { 0 };
    juce::AudioProcessorValueTreeState params;
    std::vector<float> buffer, diff;
    double sampleRate = 44100.0;
    int tauMin = 0, tauMax = 0, filled = 0, candidate = -1, count = 0, playing = -1;
};

// Todas las coordenadas estan en pixeles de la imagen del diseno
struct Estilo : juce::LookAndFeel_V4
{
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle, juce::Slider&) override
    {
        const float cy = y + h * 0.5f;
        g.setColour (juce::Colour (0xff4a505c));
        g.fillRoundedRectangle ((float) x, cy - 6, (float) w, 12, 6);
        g.setColour (juce::Colour (0xffe0161c));
        g.fillRoundedRectangle ((float) x, cy - 6, pos - x, 12, 6);
        g.setColour (juce::Colour (0xffc9ccd1));
        g.fillEllipse (pos - 13, cy - 13, 26, 26);
    }
};

struct Zona : juce::Button
{
    Zona (const juce::String& n) : juce::Button (n) { setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    void paintButton (juce::Graphics&, bool, bool) override {}
};

class Editor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget, private juce::Timer
{
public:
    Editor (VozAMidi& p) : AudioProcessorEditor (p), proc (p),
        image (juce::ImageCache::getFromMemory (BinaryData::interfaz_png, BinaryData::interfaz_pngSize))
    {
        setSize (880, 560);
        const float k = 880.0f / (float) image.getWidth();
        auto place = [&] (juce::Component& c, int x, int y, int w, int h)
        {
            addAndMakeVisible (c);
            c.setBounds (juce::roundToInt (x * k), juce::roundToInt (y * k),
                         juce::roundToInt (w * k), juce::roundToInt (h * k));
        };
        place (exportar, 962, 63, 302, 79);
        place (grabar, 1291, 63, 212, 79);
        place (importar, 400, 892, 300, 68);
        importar.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Importar voz", juce::File(),
                                                           "*.wav;*.mp3;*.aif;*.aiff;*.flac;*.ogg");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [this] (const juce::FileChooser& fc) { load (fc.getResult()); });
        };
        for (auto* s : { &gate, &clar })
        {
            s->setSliderStyle (juce::Slider::LinearHorizontal);
            s->setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            s->setLookAndFeel (&estilo);
        }
        place (gate, 66, 798, 690, 42);
        place (clar, 828, 798, 684, 42);
        gateLink = std::make_unique<Link> (p.state(), "gate", gate);
        clarLink = std::make_unique<Link> (p.state(), "clar", clar);

        grabar.onClick = [this] { proc.toggleRecord(); };
        exportar.onClick = [this]
        {
            if (proc.recording || proc.take.empty()) return;  // primero hay que grabar y detener
            chooser = std::make_unique<juce::FileChooser> ("Exportar MIDI",
                juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("voz.mid"), "*.mid");
            chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
                [this] (const juce::FileChooser& fc)
                {
                    if (fc.getResult() != juce::File()) proc.saveMidi (fc.getResult().withFileExtension ("mid"));
                });
        };
        startTimerHz (30);
    }

    ~Editor() override { gate.setLookAndFeel (nullptr); clar.setLookAndFeel (nullptr); }

    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& files, int, int) override { load (juce::File (files[0])); }

    void paint (juce::Graphics& g) override
    {
        g.addTransform (juce::AffineTransform::scale (880.0f / (float) image.getWidth()));
        g.drawImageAt (image, 0, 0);

        // Borra los datos de ejemplo con el color de fondo cercano
        auto erase = [&] (int x, int y, int w, int h, int sx, int sy)
        {
            g.setColour (image.getPixelAt (sx, sy));
            g.fillRect (x, y, w, h);
        };
        auto text = [&] (const juce::String& t, int x, int y, int w, int h, float size, juce::Colour c)
        {
            g.setColour (c);
            g.setFont (juce::Font (juce::FontOptions (size, juce::Font::bold)));
            g.drawText (t, x, y, w, h, juce::Justification::centred);
        };
        const juce::Colour red (0xffd50d14), dark (0xff252a34);

        erase (1420, 18, 128, 38, 1400, 35);   // botones de ventana: los pone el programa
        erase (60, 300, 265, 265, 62, 330);
        const int note = proc.current.load();
        text (note < 0 ? "--" : juce::MidiMessage::getMidiNoteName (note, true, true, 4), 60, 320, 265, 120, 130, red);
        text (note < 0 ? "" : juce::String (juce::roundToInt (proc.hz.load())) + " Hz", 60, 450, 265, 40, 34, dark);

        const float db = proc.level.load();
        g.setColour (juce::Colour (0xff4a505c));
        g.fillRoundedRectangle (180, 634, 1218, 26, 13);
        g.setColour (red);
        g.fillRoundedRectangle (180, 634, 1218 * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f), 26, 13);
        erase (1420, 628, 118, 40, 1545, 648);
        text (juce::String (juce::roundToInt (juce::jmax (db, -100.0f))) + " dB", 1420, 628, 118, 40, 34, dark);

        erase (625, 725, 135, 42, 615, 745);
        text (juce::String (juce::roundToInt (gate.getValue())) + " dB", 625, 725, 135, 42, 40, red);
        erase (1395, 725, 122, 42, 1385, 745);
        text (juce::String (clar.getValue(), 2), 1395, 725, 122, 42, 40, red);

        if (proc.recording)
        {
            g.setColour (red);
            g.fillRoundedRectangle (1296, 68, 202, 69, 14);
            text ("Detener", 1296, 68, 202, 69, 32, juce::Colours::white);
        }
        g.setColour (dark);
        g.fillRoundedRectangle (400, 892, 300, 68, 14);
        text ("Importar audio", 400, 892, 300, 68, 34, juce::Colours::white);
        drawRoll (g);
    }

private:
    void load (const juce::File& file)
    {
        if (file == juce::File()) return;
        if (! proc.importAudio (file))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Voz a MIDI",
                "No se pudo importar. Revisa el formato y que no este grabando.");
    }

    // Toma importada o grabada completa; en vivo, los ultimos 8 segundos; el rango de 2 octavas sigue a la ultima nota
    void drawRoll (juce::Graphics& g)
    {
        const float x0 = 459, y0 = 208, w = 1069, h = 372, row = h / 24;
        const auto& list = proc.showTake ? proc.take : proc.notes;
        if (! list.empty())
        {
            const int last = list[proc.showTake ? list.size() / 2 : list.size() - 1].note;
            if (last < low || last >= low + 24) low = last - 12;
        }
        for (int i = 0; i < 24; ++i)
        {
            const float y = y0 + h - (i + 1) * row;
            const bool black = juce::MidiMessage::isMidiNoteBlack (low + i);
            g.setColour (juce::Colour (black ? 0xff252933 : 0xff2e333e));
            g.fillRect (x0, y, w, row - 1);
            g.setColour (black ? juce::Colour (0xff15181e) : juce::Colours::white);
            g.fillRect (388.0f, y, x0 - 388, row - 1);
        }
        const double span = proc.showTake && ! list.empty() ? juce::jmax (1.0, list.back().end) : 8.0;
        const double from = proc.showTake ? 0.0 : proc.now() - 8.0;
        g.setColour (juce::Colour (0xffff2b32));
        for (auto& n : list)
        {
            const double a = juce::jmax (n.start, from), b = n.end < 0 ? proc.now() : n.end;
            if (b <= a || n.note < low || n.note >= low + 24) continue;
            g.fillRoundedRectangle (x0 + (float) ((a - from) / span) * w, y0 + h - (n.note - low + 1) * row,
                                    (float) ((b - a) / span) * w, row - 1, 5);
        }
    }

    void timerCallback() override { repaint(); }

    using Link = juce::AudioProcessorValueTreeState::SliderAttachment;
    VozAMidi& proc;
    juce::Image image;
    Estilo estilo;
      Zona grabar { "Grabar" }, exportar { "Exportar MIDI" }, importar { "Importar audio" };
    juce::Slider gate, clar;
    std::unique_ptr<Link> gateLink, clarLink;
    std::unique_ptr<juce::FileChooser> chooser;
    int low = 48;
};

juce::AudioProcessorEditor* VozAMidi::createEditor() { return new Editor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new VozAMidi(); }
