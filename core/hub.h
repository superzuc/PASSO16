// The hub: owns the Model, serves the control page (http://<pc>:8092/) and turns the page's
// commands into Model changes, published to the engine. One hub per plug-in instance.
#pragma once
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine.h"
#include "json.h"
#include "leds.h"

namespace httplib { class Server; }

namespace passo {

const std::string& builtinPage();   // resources/passo16.html, compiled in

class Hub {
 public:
  explicit Hub(Engine& e);
  ~Hub();
  bool start(int firstPort = 8092);   // tries firstPort..firstPort+9
  void stop();
  int port() const { return port_; }
  void setSampleRate(double sr) { sr_ = sr; }

  // the whole project for the host (saved with the REAPER / Ableton project)
  std::string saveState();
  bool loadState(const std::string& json);

  // the page's API, also used by the tests without HTTP
  std::string stateJson();
  std::string pollJson();
  std::string command(const std::string& body);   // returns {"ok":...}
  std::string loadSampleWav(int t, const std::string& name, const std::string& wav);
  std::string waveJson(int t, int points, int a = -1, int b = -1);   // a..b: only that part (zoom)
  std::string transientsJson(int t, int sens);   // sampler: where the hits start, for the chop

  static std::string baseDir();      // Documenti/PASSO-16 (the library: everything in here)
  static std::string samplesDir();   // Documenti/PASSO-16/samples
  static std::string banksDir();     // Documenti/PASSO-16/banche (one folder per bank)
  std::string banksJson();
  std::string libraryJson();
  std::string importBankFile(const std::string& bank, const std::string& file, const std::string& wav);
  std::vector<std::pair<int, int>> ledLog() { std::lock_guard<std::mutex> lk(mu_); return leds_.fakeSent; }   // tests

 private:
  void publish();                    // mu_ held
  void pushUndo(const std::string& key, int t, int s);
  void pump();
  void updateLeds();               // pump thread
  // banks (mu_ held)
  std::string loadBank(const std::string& name);
  std::string saveBank(const std::string& name, bool overwrite);
  std::string indexBank(const std::string& name);
  std::string loadLibraryFile(int t, const std::string& rel);
  void setSample(int t, Sample* s, const std::string& name, const std::string& path);   // mu_ held
  void setRR(int t, int idx, Sample* s, const std::string& name, const std::string& path);   // mu_ held
  void clearRR(int t);   // mu_ held
  // sampler (mu_ held): a new sound for track t that can be undone, saved as a WAV in samples
  void replaceSample(int t, Sample* s, const std::string& name, const std::string& file);
  std::string editTrack(int t, const std::string& op, int a, int b, double db);
  std::string undoSample(int t);
  std::string chop(int t, const J& pts, int end, int dest, int choke);
  void writeModel(std::string& o, bool forHost);
  bool readModel(const J& j, Model& m, std::string* names, std::string* paths);
  Trig& trig(int p, int t, int s) { return M_.pat[p].tr[t][s]; }

  Engine& eng_;
  std::mutex mu_;
  Model M_;
  std::deque<std::unique_ptr<Model>> undo_;
  std::string undoKey_;
  double undoAt_ = 0;
  std::unique_ptr<Pattern> clip_;
  std::string name_[NT], path_[NT];
  std::string rrName_[NT][NRR], rrPath_[NT][NRR];   // round-robin alternatives (empty name = free)
  std::string bank_ = "Interna";   // last bank loaded or saved (shown in the page)
  const Sample* view_[NT];           // what each track plays (for the waveform); freed only by the engine's FREE
  uint32_t version_ = 1;
  double sr_ = 48000;
  int recCount_ = 0;
  int recT_ = 0;                     // track the recording goes to
  bool recThr_ = false;              // recording started at a threshold (keep its pre-roll)
  uint32_t sid_[NT] = {};            // bumps when a track's sound changes (the page refetches the wave)
  std::vector<std::pair<std::string, std::string>> sampUndo_[NT];   // sampler undo: name, path ("" = built-in)
  int fileSeq_ = 0;

  PadLeds leds_;
  uint32_t ledState_ = 0;            // pads lit right now
  int ledCh_ = 0;                    // channel they were lit on
  double ledUntil_[NT] = {};         // play mode: flash end
  double ledRetry_ = 0;
  std::string ledStatus_;            // mu_

  std::unique_ptr<httplib::Server> srv_;
  std::thread srvThread_, pumpThread_;
  std::atomic<bool> run_{false};
  int port_ = 0;
};

}  // namespace passo
