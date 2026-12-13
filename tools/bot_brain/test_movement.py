"""Replay the real brain movement entry point with a blocked creature walk queue.

This compiles the production follow/retreat branch and production stall detector,
with a fake clock and engine boundaries. No game, map, database or provider needed.
Run: python3 tools/bot_brain/test_movement.py
"""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
brain = (root / "src/creatures/players/bot/bot_brain.cpp").read_text()
nav = (root / "src/creatures/players/bot/bot_nav.cpp").read_text()
header = (root / "src/creatures/players/bot/bot_engine_impl.hpp").read_text()
movement = brain[brain.index("bool BotEngine::brainPartyMove("):]
movement = movement[:movement.index('\n\tif (session.action == "resupply")')] + "\nreturn false;\n}\n"
detector = nav[nav.index("bool BotEngine::plannerWalkBlocked("):]
detector = detector[:detector.index('// Throw away every cached routing decision')]
threshold = re.search(r"PLANNER_STUCK_MS\s*=\s*(\d+)", header)[1]
protocol = (root / "src/creatures/players/bot/bot_brain_protocol.hpp").read_text()
routes = protocol[protocol.index("struct RetreatWaypoint {"):protocol.index("struct RetreatRouteCandidate {")]
source = r'''
#include <algorithm>
#include <optional>
#include <vector>
#include <cassert>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
''' + "namespace botbrain {\n" + routes + "}\n" + r'''
static int64_t nowMs=1000;
int64_t botMonoMs(){ return nowMs; }
int64_t OTSYS_TIME(){ return nowMs; }
struct Position {
 uint16_t x=0,y=0;uint8_t z=7;
 bool operator==(const Position&) const = default;
 static int getDiagonalDistance(Position a,Position b){return std::max(std::abs(a.x-b.x),std::abs(a.y-b.y));}
};
struct Player;
struct Party {std::shared_ptr<Player> getLeader(){return nullptr;}};
struct Player {
 std::deque<int> listWalkDir;
 void setChaseMode(bool){} void setFollowCreature(std::nullptr_t){} void stopEventWalk(){}
 std::shared_ptr<Party> getParty(){return nullptr;}
};
struct BotState {uint32_t guid=1,pendingWalkPauseEventId=0;Position currentPos;
 std::shared_ptr<Player> player=std::make_shared<Player>();
 auto getPlayer(){return player;}
};
struct Session {
 std::string action="retreat",actionId="goal";int64_t started=0,lastMove=0;
 uint32_t retreatScript=0,skipped=0;size_t retreatWaypoint=0,retreatLimit=0;
 std::optional<botbrain::RetreatWaypoint> alternateHome;
};
struct Waypoint { Position pos; bool isWalkOnFc=false; };
struct HuntScript { uint32_t id; std::vector<Waypoint> travelFromWaypoints; };
struct WaypointFollowConfig { std::string logPrefix; };
struct FollowResult { bool inProgress; };
bool isWalkOnFcTile(Position) { return false; }
struct Game {
 struct Map {
  bool canWalkTo(const std::shared_ptr<Player>&, Position) {return true;}
 } map;
};
Game& g_game(){static Game game;return game;}
struct Runtime {uint32_t autonomous=1;bool isAutonomous(uint32_t id){return id==autonomous;}std::unordered_map<uint32_t,Session> sessions{{1,Session{}}};};
struct PlannerStuck {Position lastPos;size_t lastQueue=0;int64_t sinceMs=0;};
static std::unordered_map<uint32_t,PlannerStuck> s_plannerStuck;
class BotEngine {
public:
 Runtime runtime;Runtime* brain_=&runtime;int plans=0,replans=0,completed=0;
 std::vector<HuntScript> huntScripts_;
 size_t exposedSteps=0;int blockedPlans=0;Position destination;std::string reason;
 void clearPlannerWalk(uint32_t){}
 FollowResult followWaypoints(BotState&, const std::vector<Waypoint>& steps, size_t& index,
                              uint32_t&, const WaypointFollowConfig&){
  exposedSteps=steps.size();index=steps.size();return {false};
 }
 bool brainOwns(uint32_t){return true;} bool brainSafetyPause(BotState&){return false;}
 void finishBrain(BotState&,const char*,const char* why){reason=why;completed++;runtime.sessions[1].actionId.clear();}
 bool planScopedWalk(BotState&,const Position& at,int){destination=at;plans++;return plans>blockedPlans;}
 bool goToWithDoors(BotState&,const Position&,int){plans++;return true;}
 bool tryFollowLeaderTrail(BotState&,std::shared_ptr<Player>){return false;}
 void castLog(BotState&,const std::string&){}
 bool plannerWalkBlocked(BotState&,const std::shared_ptr<Player>&);
 void plannerReplan(BotState&,const std::shared_ptr<Player>& p){replans++;p->listWalkDir.clear();}
 bool brainPartyMove(BotState&,const Position&);
};
'''
source += f"constexpr int64_t PLANNER_STUCK_MS={threshold};\n" + detector + movement
source += r'''
int main(){
 Position home{30,30,6};
 {BotEngine e;BotState b;b.player->listWalkDir={1,1};s_plannerStuck.clear();nowMs=1000;
  e.brainPartyMove(b,home);assert(e.plans==0);nowMs+=PLANNER_STUCK_MS+1;
  e.brainPartyMove(b,home);assert(e.replans==1 && e.plans==1);}
 {BotEngine e;BotState b;b.player->listWalkDir={1,1};s_plannerStuck.clear();nowMs=1000;
  e.brainPartyMove(b,home);nowMs+=PLANNER_STUCK_MS+1;b.currentPos.x++;
  e.brainPartyMove(b,home);assert(e.replans==0 && e.plans==0);}
 {BotEngine e;BotState b;b.pendingWalkPauseEventId=99;nowMs=10000;
  e.brainPartyMove(b,home);assert(e.plans==0 && e.replans==0);}
 {BotEngine e;BotState b;b.currentPos=home;nowMs=10000;
  e.brainPartyMove(b,home);assert(e.completed==1 && e.plans==0);}
 // The real movement branch must hand the follower only the town prefix.
 {BotEngine e;BotState b;nowMs=6000;Position temple{33023,31521,11};b.currentPos={33037,31483,11};
  auto& s=e.runtime.sessions.at(1);s.retreatScript=1223;s.retreatLimit=2;
  e.huntScripts_={{1223,{{{33037,31483,11}},{{33024,31528,11}},{{32210,32298,6}}}}};
  e.brainPartyMove(b,temple);assert(e.exposedSteps==2 && s.retreatScript==0 && e.plans==0);
  nowMs+=500;e.brainPartyMove(b,temple);assert(e.plans==1 && e.destination==temple);
  b.currentPos=temple;nowMs+=500;e.brainPartyMove(b,temple);assert(e.reason=="party_rejoined");}
 // Do not convert a blocked centre into a failed retreat before trying the legal arrival ring.
 {BotEngine e;BotState b;nowMs=6000;e.blockedPlans=1;
  e.brainPartyMove(b,home);assert(e.plans==1 && e.completed==0);
  nowMs+=499;e.brainPartyMove(b,home);assert(e.plans==1);
  ++nowMs;e.brainPartyMove(b,home);assert(e.plans==2 && e.destination.z==home.z);
  assert(Position::getDiagonalDistance(home,e.destination)==3);
  b.currentPos=e.destination;nowMs+=500;e.brainPartyMove(b,home);assert(e.reason=="party_rejoined");}
 {BotEngine e;BotState b;nowMs=6000;e.blockedPlans=2;
  e.brainPartyMove(b,home);nowMs+=500;e.brainPartyMove(b,home);nowMs+=500;e.brainPartyMove(b,home);
  assert(e.plans==2 && e.completed==1 && e.reason=="return_route_unavailable");}
 std::cout<<"PASS: blocked walk recovers, progressing walk and pending pause wait, arrival stops movement\n";
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    (path / "movement.cpp").write_text(source)
    subprocess.run(["g++", "-std=c++20", "-O0", str(path / "movement.cpp"), "-o", str(path / "movement")], check=True)
    subprocess.run([str(path / "movement")], check=True)
