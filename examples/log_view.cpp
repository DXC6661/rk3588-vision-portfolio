// Standalone C++14 adaptation of a Qt log view. Single UI thread only.
#include <cstddef>
#include <deque>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

class LogView {
    struct Entry { std::string text; bool periodic; };
    const std::size_t capacity;
    std::deque<Entry> history;
    std::deque<std::string> visible;
    bool paused = false, atEnd = true, hidePeriodic = false, dirty = false;

    void refresh() {
        if (paused || !atEnd || !dirty) return;
        visible.clear();
        for (const auto& entry : history)
            if (!hidePeriodic || !entry.periodic) visible.push_back(entry.text);
        dirty = false;
    }

public:
    explicit LogView(std::size_t limit = 5000) : capacity(limit) {
        if (!limit) throw std::invalid_argument("empty log capacity");
    }

    void append(std::string text, bool periodic = false) {
        // When following the tail, evict a visible row only if it passed the filter.
        const bool follow = !paused && atEnd;
        if (history.size() == capacity) {
            if (follow && (!hidePeriodic || !history.front().periodic))
                visible.pop_front();
            history.pop_front();
        }
        history.push_back({std::move(text), periodic});
        if (!follow) dirty = true;
        else if (!hidePeriodic || !periodic) visible.push_back(history.back().text);
    }

    void pause(bool value) { paused = value; refresh(); }
    void followTail(bool value) { atEnd = value; refresh(); }
    void filter(bool value) { hidePeriodic = value; dirty = true; refresh(); }
    const std::deque<std::string>& rows() const { return visible; }
    std::vector<std::string> exportAll() const {
        std::vector<std::string> result;
        for (const auto& e : history) result.push_back(e.text);
        return result;
    }
};

int main() {
    LogView log(3);
    log.append("A");
    log.append("heartbeat", true);
    log.filter(true);
    log.pause(true);
    log.append("B");
    log.append("C");
    if (log.rows() != std::deque<std::string>{"A"}) return 1;
    if (log.exportAll() != std::vector<std::string>{"heartbeat", "B", "C"}) return 2;
    log.pause(false);
    if (log.rows() != std::deque<std::string>{"B", "C"}) return 3;
    log.append("D"); // Evicts the hidden heartbeat.
    if (log.rows() != std::deque<std::string>{"B", "C", "D"}) return 4;
    log.followTail(false);
    log.append("tick", true);
    log.filter(false);
    if (log.rows().front() != "B") return 5;
    log.followTail(true);
    if (log.rows() != std::deque<std::string>{"C", "D", "tick"}) return 6;
    std::cout << "PASS: 6 log-view checks\n";
}
