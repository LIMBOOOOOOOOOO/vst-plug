#include "Dsp.h"
static juce::String U (const char* s) { return juce::String::fromUTF8 (s); }

struct Proc : juce::AudioProcessor
{
    juce::AudioBuffer<float> source, result; std::vector<float> mono;
    Vec beats; int one = 0; double fileSr = 44100, hostSr = 44100, resultBpm = 120; juce::String name;
    std::atomic<double> hostBpm { 0 };
    juce::CriticalSection lock; const juce::AudioBuffer<float>* playing = nullptr; double pos = 0; bool clicks = false;

    Proc() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                              .withOutput ("Out", juce::AudioChannelSet::stereo())) {}
    void stop() { const juce::ScopedLock l (lock); playing = nullptr; }
    void play (bool res) {
        const juce::ScopedLock l (lock);
        auto* b = res ? &result : &source;
        if (playing == b) { playing = nullptr; return; }
        if (b->getNumSamples() > 0) { playing = b; pos = 0; clicks = true; }
    }
    void prepareToPlay (double sr, int) override { hostSr = sr; }
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& out, juce::MidiBuffer&) override {
        if (auto* ph = getPlayHead()) if (auto p = ph->getPosition()) if (auto b = p->getBpm()) hostBpm = *b;
        const juce::ScopedTryLock l (lock);
        if (! l.isLocked() || playing == nullptr) return;
        const double step = fileSr / hostSr, T = 60.0 / resultBpm * fileSr;
        for (int n = 0; n < out.getNumSamples(); ++n, pos += step) {
            int i = (int) pos;
            if (i >= playing->getNumSamples()) { playing = nullptr; return; }
            double since = 1e9;
            if (playing == &result) since = std::fmod (pos, T);
            else { auto it = std::upper_bound (beats.begin(), beats.end(), pos); if (it != beats.begin()) since = pos - *(it - 1); }
            float click = clicks && since < 0.02 * fileSr ? 0.25f * (float) std::sin (6.2831853 * 1500 * since / fileSr) : 0.0f;
            for (int c = 0; c < out.getNumChannels(); ++c)
                out.addSample (c, n, playing->getSample (std::min (c, playing->getNumChannels() - 1), i) + click);
        }
    }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Rovnaya Setka"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
};

struct Editor : juce::AudioProcessorEditor, juce::FileDragAndDropTarget, juce::DragAndDropContainer
{
    Proc& p; double view = 0, pps = 100, startView = 0; int drag = -1; juce::File exported;
    juce::TextButton open, playA, dbl, half, align, playB, take;
    juce::ToggleButton keep; juce::TextEditor bpm; juce::Label status;
    std::unique_ptr<juce::FileChooser> chooser;

    Editor (Proc& owner) : AudioProcessorEditor (owner), p (owner) {
        auto button = [this] (juce::TextButton& b, const char* text, std::function<void()> f) {
            b.setButtonText (U (text)); b.onClick = f; addAndMakeVisible (b); };
        button (open, "Открыть", [this] {
            chooser = std::make_unique<juce::FileChooser> ("Track", juce::File(), "*.wav;*.mp3;*.flac;*.aif;*.aiff");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this] (const juce::FileChooser& c) { load (c.getResult()); }); });
        button (playA, "Оригинал", [this] { p.play (false); });
        button (dbl, "Долей x2", [this] { resize2 (true); });
        button (half, "Долей /2", [this] { resize2 (false); });
        button (align, "Выровнять", [this] { run(); });
        button (playB, "Результат", [this] { p.play (true); });
        button (take, "Тащи в DAW", [] {});
        take.addMouseListener (this, false);
        keep.setButtonText (U ("Сохранить тон")); keep.setToggleState (true, juce::dontSendNotification);
        bpm.setInputRestrictions (7, "0123456789.");
        status.setText (U ("Перетащи трек в окно. Линию тяни мышью, двойной клик: добавить, правый: удалить, Shift+клик: это «раз»."), juce::dontSendNotification);
        for (auto* c : std::initializer_list<juce::Component*> { &keep, &bpm, &status }) addAndMakeVisible (c);
        setSize (900, 420);
    }
    void resized() override {
        auto r = getLocalBounds().reduced (8);
        status.setBounds (r.removeFromBottom (40));
        auto row = r.removeFromBottom (32);
        for (auto* c : std::initializer_list<juce::Component*> { &open, &playA, &dbl, &half, &bpm, &keep, &align, &playB, &take })
            c->setBounds (row.removeFromLeft (c == &bpm ? 70 : c == &keep ? 140 : 96).reduced (2));
    }
    void changed() { exported = juce::File(); repaint(); }
    void load (const juce::File& f) {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
        if (r == nullptr || r->lengthInSamples > r->sampleRate * 600) { status.setText (U ("Не открылось. Нужен аудиофайл до 10 минут."), juce::dontSendNotification); return; }
        p.stop();
        const int len = (int) r->lengthInSamples, ch = std::min (2, (int) r->numChannels);
        p.source.setSize (ch, len); r->read (&p.source, 0, len, 0, true, true);
        p.mono.assign (len, 0.0f);
        for (int c = 0; c < ch; ++c) for (int i = 0; i < len; ++i) p.mono[i] += p.source.getSample (c, i) / ch;
        p.fileSr = r->sampleRate; p.name = f.getFileNameWithoutExtension(); p.result.setSize (0, 0);
        auto found = detect (p.mono, p.fileSr);
        { const juce::ScopedLock l (p.lock); p.beats = found; p.one = 0; }
        double host = p.hostBpm, est = 120;
        if (found.size() > 1) est = 60.0 * p.fileSr * (found.size() - 1) / (found.back() - found.front());
        bpm.setText (juce::String (host > 0 ? host : std::round (est), 2));
        status.setText (U ("Долей: ") + juce::String ((int) found.size()) + U (", темп трека около ") + juce::String (est, 1), juce::dontSendNotification);
        view = 0; changed();
    }
    void resize2 (bool twice) {
        const juce::ScopedLock l (p.lock);
        Vec v;
        for (int i = 0; i < (int) p.beats.size(); ++i) {
            if (twice) { v.push_back (p.beats[i]); if (i + 1 < (int) p.beats.size()) v.push_back ((p.beats[i] + p.beats[i + 1]) / 2); }
            else if (i % 2 == p.one % 2) v.push_back (p.beats[i]);
        }
        p.beats = v; p.one = twice ? p.one * 2 : p.one / 2; changed();
    }
    void run() {
        double t = bpm.getText().getDoubleValue();
        if (t < 30 || t > 400 || p.beats.size() < 2 || p.one >= (int) p.beats.size()) return;
        p.stop();
        p.result = warp (p.source, p.mono, p.beats, p.one, t, p.fileSr, keep.getToggleState()); p.resultBpm = t;
        auto dir = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("RovnayaSetka");
        dir.createDirectory();
        exported = dir.getNonexistentChildFile (p.name + "_" + juce::String (t, 2) + "bpm", ".wav");
        juce::WavAudioFormat wav;
        auto stream = exported.createOutputStream();
        std::unique_ptr<juce::AudioFormatWriter> w (stream ? wav.createWriterFor (stream.get(), p.fileSr, (unsigned) p.result.getNumChannels(), 24, {}, 0) : nullptr);
        if (w == nullptr) { status.setText (U ("Не удалось записать файл."), juce::dontSendNotification); exported = juce::File(); return; }
        stream.release(); w->writeFromAudioSampleBuffer (p.result, 0, p.result.getNumSamples());
        status.setText (U ("Готово: ") + exported.getFullPathName(), juce::dontSendNotification);
    }
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& f, int, int) override { load (juce::File (f[0])); }
    double toX (double s) const { return (s / p.fileSr - view) * pps; }
    void paint (juce::Graphics& g) override {
        g.fillAll (juce::Colour (0xff14213d));
        const int h = getHeight() - 90, len = (int) p.mono.size();
        g.setColour (juce::Colour (0xff8fb3d9));
        for (int x = 0; x < getWidth() && len > 0; ++x) {
            int a = (int) ((view + x / pps) * p.fileSr), b = std::min (len, (int) ((view + (x + 1) / pps) * p.fileSr));
            float m = 0; for (int i = a; i < b; ++i) m = std::max (m, std::abs (p.mono[i]));
            g.fillRect ((float) x, h * (0.5f - m * 0.45f), 1.0f, std::max (1.0f, h * m * 0.9f));
        }
        for (int i = 0; i < (int) p.beats.size(); ++i) {
            bool first = i == p.one;
            g.setColour (first ? juce::Colour (0xffff5a5f) : juce::Colour (0xffffb000));
            g.fillRect ((float) toX (p.beats[i]), 0.0f, first ? 4.0f : 1.5f, (float) h);
        }
    }
    void mouseDown (const juce::MouseEvent& e) override {
        if (e.eventComponent != this) return;
        drag = -1; startView = view;
        for (int i = 0; i < (int) p.beats.size(); ++i) if (std::abs (toX (p.beats[i]) - e.x) < 7) drag = i;
        if (drag < 0) return;
        if (e.mods.isShiftDown()) { p.one = drag; changed(); }
        else if (e.mods.isPopupMenu()) {
            const juce::ScopedLock l (p.lock);
            p.beats.erase (p.beats.begin() + drag); if (drag < p.one) --p.one; drag = -1; changed(); }
    }
    void mouseDrag (const juce::MouseEvent& e) override {
        if (e.eventComponent == &take) {
            if (exported.existsAsFile() && ! isDragAndDropActive())
                performExternalDragDropOfFiles ({ exported.getFullPathName() }, false, &take);
            return; }
        if (drag < 0) { view = std::max (0.0, startView - e.getDistanceFromDragStartX() / pps); repaint(); return; }
        const juce::ScopedLock l (p.lock);
        double lo = drag > 0 ? p.beats[drag - 1] + p.fileSr * 0.05 : 0;
        double hi = drag + 1 < (int) p.beats.size() ? p.beats[drag + 1] - p.fileSr * 0.05 : p.mono.size() - 1.0;
        p.beats[drag] = std::max (lo, std::min (hi, (view + e.x / pps) * p.fileSr)); changed();
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override {
        double s = (view + e.x / pps) * p.fileSr;
        if (e.eventComponent != this || s >= p.mono.size()) return;
        const juce::ScopedLock l (p.lock);
        auto it = std::upper_bound (p.beats.begin(), p.beats.end(), s);
        if (it - p.beats.begin() <= p.one && ! p.beats.empty()) ++p.one;
        p.beats.insert (it, s); changed();
    }
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
        if (e.mods.isCommandDown()) pps = juce::jlimit (15.0, 2000.0, pps * (w.deltaY > 0 ? 1.25 : 0.8));
        else view = std::max (0.0, view - w.deltaY * 400 / pps);
        repaint();
    }
};
juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
