// The hub: owns the Model and turns the page's commands into Model changes, published to the
// engine. One hub per plug-in instance. The page is served by one web server shared by every
// PASSO-16 in the process (http://<pc>:8092/): each instance has its number, /1/, /2/, /3/...
// ("/" = the first one), so each track's PASSO-16 has its own page.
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
#include "launchpad.h"
#include "leds.h"

namespace httplib { class Server; }

namespace passo {

const std::string& builtinPage();   // resources/passo16.html, compiled in

class Hub {
 public:
  explicit Hub(Engine& e);
  ~Hub();
  bool start(int firstPort = 8092);   // the shared server tries firstPort..firstPort+9
  void stop();
  int port() const;                  // of the shared server
  int instance() const { return inst_; }   // 1, 2, 3...: its page is /<n>/
  void setTrackName(const std::string& n) { std::lock_guard<std::mutex> lk(mu_); track_ = n; }
  std::string trackName() { std::lock_guard<std::mutex> lk(mu_); return track_; }
  void setSampleRate(double sr) { sr_ = sr; }

  // the whole project for the host (saved with the REAPER / Ableton project)
  std::string saveState();
  bool loadState(const std::string& json);

  // the page's API, also used by the tests without HTTP
  std::string stateJson(bool full = false);   // full: the steps of every pattern (else only the one playing / next)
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
  // The banks in the order of the "Banca" parameter: 0 = Interna, then the folders A..Z (as the
  // page lists them). Cached for a second (the controller formats the parameter with it).
  static std::vector<std::string> bankNames();
  // The patterns of instance `inst` as the "Pattern" parameter shows them: "P1", "P9 · Strofa"...
  static std::vector<std::string> patternNames(int inst);
  // "Banca" from the host (the GL-8 bridge in REAPER, automation): any thread, no file work
  // here. The pump thread loads it and it goes in at the end of the loop (right away if stopped).
  // at: the 16th of the project it has to be in for (the scaletta), -1 = the end of the loop.
  void requestBank(int index, int64_t at = -1) { bankReqAt_.store(at); bankReq_.store(index); bankReqSeq_.fetch_add(1); }
  int bankIndex() const { return bankIdx_.load(); }      // the bank in use, as "Banca" index
  uint32_t bankSeq() const { return bankSeq_.load(); }   // bumps when it changes
  std::vector<std::pair<int, int>> ledLog() { std::lock_guard<std::mutex> lk(mu_); return leds_.fakeSent; }   // tests

  // For the Launchpad (one for every PASSO-16, see launchpad.h). n = number of the instance.
  static std::vector<int> instances();                              // their numbers, in order
  static bool padView(int n, PadView& v);                           // false: it is not there (any more)
  static void padCommand(int n, const std::string& json);
  static void padBank(int n, int index);                            // at the end of the loop
  static void padMute(int n);                                       // on / off (in solo: solo off)
  static void padSolo(int n);                                       // on / off; one solo at a time
  // The BeatStep's pad lights: off unless turned on from the page (one choice for the PC, kept in
  // Documenti/PASSO-16): the BeatStep may be somebody else's, like the mixer of GL-8, which lights the
  // chosen channels. Off = its MIDI output is not even opened.
  static bool beatstepLights();
  static void setBeatstepLights(bool on);
  static void updateSilent();                                       // mute + solo -> Engine::silent

  // Folders of patterns ("Liveset", "Festa"...): each one keeps its patterns with their names and the
  // sounds that go with them (bank, samples, parameters, mutes, swing). One is in use, the others wait
  // in the project, untouched. They go together for every PASSO-16 of the process: the page's
  // command on one of them reaches all (the ones that do not have that folder yet make it, empty).
  // A locked folder does not let anyone change its patterns (page, Launchpad, BeatStep, live rec).
  std::string folder();
  bool patLocked() const { return patLock_.load(); }

 private:
  struct Folder {
    std::string name;
    bool lock = false;
    int pat = 0;           // the pattern it was on
    std::string data;      // as saveState (empty for the one in use: it is M_)
  };
  static std::string folderCommand(Hub& from, const std::string& c, const J& j);   // no lock held
  std::string folderGo(const std::string& name, bool copy);   // makes it if it is not there; "" = ok
  int folderIndex(const std::string& name) const;             // mu_ held, -1 = none
  std::string modelJson();                                    // mu_ held
  // a saved state with its sounds, read from disk: ready to go in
  struct Loaded {
    std::unique_ptr<Model> m;
    std::string names[NT], paths[NT], rrNames[NT][NRR], rrPaths[NT][NRR], bank;
    Sample* smp[NT] = {};
    Sample* rr[NT][NRR] = {};
    ~Loaded();
  };
  bool readState(const J& j, Loaded& l);                      // no lock: files only
  void applyState(Loaded& l);                                 // mu_ held; then publish()
  // an undo step: the head + only the steps in use (a whole Model is 3.7 MB)
  struct Snapshot {
    ModelHead head;
    struct Pat { int len; char name[32]; std::vector<std::pair<uint16_t, Trig>> tr; };
    std::vector<Pat> pats;
  };
  static void takeSnapshot(const Model& m, Snapshot& s);
  static void putSnapshot(const Snapshot& s, Model& m);
  void patternsChanged();            // mu_ held: some were added / removed, nobody stays past the end
  bool validP(int p) const { return p >= 0 && p < M_.npat; }
  void publish();                    // mu_ held
  void pushUndo(const std::string& key, int t, int s);
  void pump();
  void updateLeds();               // pump thread
  // banks: a bank read from disk, ready to go in (Sample* owned until applied)
  struct Kit {
    std::string bank;            // its name
    bool interna = false;
    struct Slot {
      bool set = false;
      Sample* s = nullptr;
      std::string name, path, trackName;
      int16_t p[NP];
      uint8_t choke = 0, rrMode = 0;
      Sample* rr[NRR] = {};
      std::string rrName[NRR], rrPath[NRR];
    } slot[NT];
    ~Kit();
  };
  std::string prepareKit(const std::string& name, Kit& k);   // no lock: files only
  void applyKit(Kit& k);                                      // mu_ held
  void setBankName(const std::string& name);                  // mu_ held: bank_ + index for the host
  void pumpBank();                                            // pump thread: a "Banca" request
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
  void writeModel(std::string& o, bool forHost, bool allSteps);
  bool readModel(const J& j, Model& m, std::string* names, std::string* paths);
  Trig& trig(int p, int t, int s) { return M_.pat[p].tr[t][s]; }

  Engine& eng_;
  std::mutex mu_;
  Model M_;
  std::deque<std::unique_ptr<Snapshot>> undo_;
  std::mutex namesMu_;               // patNames_ only: the host's window thread reads it
  std::vector<std::string> patNames_;
  std::string undoKey_;
  double undoAt_ = 0;
  std::unique_ptr<Pattern> clip_;
  std::string name_[NT], path_[NT];
  std::string rrName_[NT][NRR], rrPath_[NT][NRR];   // round-robin alternatives (empty name = free)
  std::vector<Folder> folders_{Folder{"Principale"}};   // mu_
  int curF_ = 0;                                         // mu_
  std::atomic<bool> patLock_{false};                     // folders_[curF_].lock
  std::string bank_ = "Interna";   // last bank loaded or saved (shown in the page)
  std::atomic<int> bankReq_{-1}, bankIdx_{0};
  std::atomic<int64_t> bankReqAt_{-1};
  std::atomic<uint32_t> bankReqSeq_{0};
  std::atomic<uint32_t> bankDone_{0};   // the last request handled
  std::atomic<bool> bankBusy_{false};   // reading its files
  std::atomic<bool> instMute_{false}, instSolo_{false};   // the whole PASSO-16 (not saved with the project)
  std::string bankErr_;            // mu_: why the last "Banca" did not load
  std::atomic<uint32_t> bankSeq_{0};
  std::unique_ptr<Kit> pendingKit_;   // mu_: waiting for KIT_GO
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

  std::thread pumpThread_;
  std::atomic<bool> run_{false};
  int inst_ = 0;
  std::string track_;                // the host's track name (shown in the page)
};

}  // namespace passo
