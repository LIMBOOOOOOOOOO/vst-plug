#pragma once
#include <numeric>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using Vec = std::vector<double>;

inline Vec detect (const std::vector<float>& x, double sr)
{
    const int H = 512, N = 1024, n = ((int) x.size() - N) / H;
    if (n < 200) return {};
    juce::dsp::FFT fft (10);
    std::vector<float> raw (n), o (n), prev (N / 2), buf (2 * N);
    for (int i = 0; i < n; ++i) {
        std::fill (buf.begin(), buf.end(), 0.0f);
        for (int k = 0; k < N; ++k) buf[k] = x[i * H + k] * (0.5f - 0.5f * std::cos (6.2831853f * k / N));
        fft.performFrequencyOnlyForwardTransform (buf.data());
        for (int k = 1; k < N / 2; ++k) {
            float m = std::log1p (10.0f * buf[k]);
            if (i > 0) raw[i] += std::max (0.0f, m - prev[k]);
            prev[k] = m;
        }
    }
    double sq = 0;
    for (int i = 0; i < n; ++i) {
        int a = std::max (0, i - 35), b = std::min (n, i + 35);
        float mean = std::accumulate (raw.begin() + a, raw.begin() + b, 0.0f) / (b - a);
        o[i] = std::max (0.0f, raw[i] - mean); sq += o[i] * o[i];
    }
    float norm = (float) std::sqrt (sq / n) + 1e-9f;
    for (auto& v : o) v /= norm;
    double fps = sr / H, best = -1, p = fps / 2;
    for (int L = (int) (fps * 0.3); L <= (int) fps; ++L) {
        double s = 0;
        for (int i = L + 1; i < n; ++i) s += o[i] * (o[i - L] + 0.5 * (o[i - L - 1] + o[i - L + 1]));
        double w = std::log2 (60 * fps / L / 115) / 0.9;
        s *= std::exp (-0.5 * w * w) / (n - L);
        if (s > best) { best = s; p = L; }
    }
    Vec sc (n); std::vector<int> back (n, -1);
    for (int i = 0; i < n; ++i) {
        double b = -1e9;
        for (int j = std::max (0, (int) (i - 2 * p)); j <= i - p / 2; ++j) {
            double l = std::log ((i - j) / p), v = sc[j] - 100 * l * l;
            if (v > b) { b = v; back[i] = j; }
        }
        sc[i] = o[i] + (back[i] < 0 ? 0 : b);
    }
    int e = (int) (std::max_element (sc.end() - std::min (n, (int) (2 * p)), sc.end()) - sc.begin());
    Vec beats;
    for (; e >= 0; e = back[e]) {
        int m = e;
        for (int j = std::max (0, e - 4); j <= std::min (n - 1, e + 4); ++j) if (o[j] > o[m]) m = j;
        int c = m * H + N / 2, pos = c; double rise = 0.7, h[3] = {};
        int k = 0;
        for (int s = std::max (1, c - 1500); s < std::min ((int) x.size() - 96, c + 1000); s += 96, ++k) {
            double q = 1e-7;
            for (int i = s; i < s + 96; ++i) q += std::pow (x[i] - x[i - 1], 2);
            q = std::log (q);
            if (k >= 3 && q - (h[0] + h[1] + h[2]) / 3 > rise) { rise = q - (h[0] + h[1] + h[2]) / 3; pos = s; }
            h[k % 3] = q;
        }
        if (beats.empty() || pos < beats.back()) beats.push_back (pos);
    }
    std::reverse (beats.begin(), beats.end());
    return beats;
}

// Начинает с доли first и ставит каждую следующую ровно на сетку
inline juce::AudioBuffer<float> warp (const juce::AudioBuffer<float>& in, const std::vector<float>& mono,
                                      const Vec& beats, int first, double bpm, double sr, bool keep)
{
    const double T = 60.0 / bpm * sr; const int len = in.getNumSamples();
    std::vector<std::pair<double, double>> pts; // выход, вход
    for (int i = first; i < (int) beats.size(); ++i) {
        double b = (i - first) * T, a = beats[i];
        if (! keep) { pts.push_back ({ b, a }); continue; }
        double gap = T;
        if (i > first) gap = std::min (gap, a - beats[i - 1]);
        if (i + 1 < (int) beats.size()) gap = std::min (gap, beats[i + 1] - a);
        double pre = std::min (0.03 * sr, gap * 0.2), post = std::min (0.05 * sr, gap * 0.3);
        pts.push_back ({ b - pre, a - pre }); pts.push_back ({ b + post, a + post });
    }
    auto last = pts.back();
    pts.push_back ({ last.first + len - last.second, (double) len });
    const int total = (int) pts.back().first, ch = in.getNumChannels();
    juce::AudioBuffer<float> out (ch, total); out.clear();
    size_t j = 0;
    auto map = [&] (double t) {
        while (j + 2 < pts.size() && t >= pts[j + 1].first) ++j;
        auto [x0, y0] = pts[j]; auto [x1, y1] = pts[j + 1];
        return y0 + (t - x0) * (y1 - y0) / std::max (1.0, x1 - x0);
    };
    auto at = [len] (const float* d, int i) { return i >= 0 && i < len ? d[i] : 0.0f; };
    if (! keep) {
        for (int n = 0; n < total; ++n) {
            double pos = map (n); int i = (int) pos; float u = (float) (pos - i);
            for (int c = 0; c < ch; ++c) {
                auto* d = in.getReadPointer (c);
                float p = at (d, i - 1), q = at (d, i), r = at (d, i + 1), z = at (d, i + 2);
                out.setSample (c, n, q + 0.5f * u * (r - p + u * (2 * p - 5 * q + 4 * r - z + u * (3 * (q - r) + z - p))));
            }
        }
        return out;
    }
    const int N = 2048, H = 1024, R = 700; int prev = 0; bool has = false;
    for (int n = -H; n < total; n += H) {
        int pos = juce::roundToInt (map (n + H) - H);
        bool locked = std::abs ((pts[j + 1].second - pts[j].second) - (pts[j + 1].first - pts[j].first)) < 1;
        if (! locked && has) {
            int t = prev + H, bp = pos; double best = -1e18;
            auto score = [&] (int q) {
                double xy = 0, yy = 1e-9;
                for (int i = 0; i < N; i += 4) { float y = at (mono.data(), q + i); xy += y * at (mono.data(), t + i); yy += y * y; }
                double s = xy / std::sqrt (yy);
                if (s > best) { best = s; bp = q; }
            };
            for (int q = pos - R; q <= pos + R; q += 6) score (q);
            for (int q = bp - 5, end = bp + 5; q <= end; ++q) score (q);
            pos = bp;
        }
        for (int i = std::max (0, -n); i < N && n + i < total; ++i) {
            float w = 0.5f - 0.5f * std::cos (6.2831853f * i / N);
            for (int c = 0; c < ch; ++c) out.addSample (c, n + i, w * at (in.getReadPointer (c), pos + i));
        }
        prev = pos; has = true;
    }
    return out;
}
