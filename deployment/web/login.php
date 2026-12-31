<?php

use MyAAC\Models\BoostedCreature;
use MyAAC\Models\PlayerOnline;
use MyAAC\Models\Account;
use MyAAC\Models\Player;
use MyAAC\RateLimit;

require_once 'common.php';
require_once SYSTEM . 'functions.php';
require_once SYSTEM . 'init.php';
require_once SYSTEM . 'status.php';

# error function
function sendError($message, $code = 3){
	$ret = [];
	$ret['errorCode'] = $code;
	$ret['errorMessage'] = $message;
	die(json_encode($ret));
}

# vocation name for the character list (#214)
# MyAAC's Player::vocation_name reads the `core.vocations` setting, whose default stops at
# Elite Knight (id 8). Canary 15.x adds Monk (9) and Exalted Monk (10), so without this every
# monk was listed as "Unknown". The setting wins when it names the id; otherwise fall back to
# the names in data/XML/vocations.xml.
function char_vocation_name($player) {
	static $canary = [0 => 'None', 1 => 'Sorcerer', 2 => 'Druid', 3 => 'Paladin', 4 => 'Knight',
		5 => 'Master Sorcerer', 6 => 'Elder Druid', 7 => 'Royal Paladin', 8 => 'Elite Knight',
		9 => 'Monk', 10 => 'Exalted Monk'];
	$name = $player->vocation_name;
	if ($name === 'Unknown' || $name === null || $name === '') {
		$name = $canary[(int)$player->vocation] ?? 'Unknown';
	}
	return $name;
}

# event schedule function
function parseEvent($table1, $date, $table2)
{
	if ($table1) {
		if ($date) {
			if ($table2) {
				$date = $table1->getAttribute('startdate');
				return date_create("{$date}")->format('U');
			} else {
				$date = $table1->getAttribute('enddate');
				return date_create("{$date}")->format('U');
			}
		} else {
			foreach($table1 as $attr) {
				if ($attr) {
					return $attr->getAttribute($table2);
				}
			}
		}
	}
	return 'error';
}

$request = json_decode(file_get_contents('php://input'));
$action = $request->type ?? '';

/** @var OTS_Base_DB $db */
/** @var array $config */

switch ($action) {
	case 'cacheinfo':
		$playersonline = PlayerOnline::count();
		die(json_encode([
			'playersonline' => $playersonline,
			'twitchstreams' => 0,
			'twitchviewer' => 0,
			'gamingyoutubestreams' => 0,
			'gamingyoutubeviewer' => 0
		]));

	case 'eventschedule':
		$eventlist = [];
		// the server writes events_calendar.xml at startup (every window resolved to dates);
		// events.xml itself may hold dates without a year
		$file_path = config('server_path') . 'data/XML/events_calendar.xml';
		if (!file_exists($file_path)) {
			$file_path = config('server_path') . 'data/XML/events.xml';
		}
		if (!file_exists($file_path)) {
			die(json_encode([]));
		}
		$xml = new DOMDocument;
		$xml->load($file_path);
		$tmplist = [];
		$tableevent = $xml->getElementsByTagName('event');

		foreach ($tableevent as $event) {
			if ($event) { $tmplist = [
			'colorlight' => parseEvent($event->getElementsByTagName('colors'), false, 'colorlight'),
			'colordark' => parseEvent($event->getElementsByTagName('colors'), false, 'colordark'),
			'description' => parseEvent($event->getElementsByTagName('description'), false, 'description'),
			'displaypriority' => intval(parseEvent($event->getElementsByTagName('details'), false, 'displaypriority')),
			'enddate' => intval(parseEvent($event, true, false)),
			'isseasonal' => getBoolean(intval(parseEvent($event->getElementsByTagName('details'), false, 'isseasonal'))),
			'name' => $event->getAttribute('name'),
			'startdate' => intval(parseEvent($event, true, true)),
			'specialevent' => intval(parseEvent($event->getElementsByTagName('details'), false, 'specialevent'))
				];
			$eventlist[] = $tmplist; } }
		die(json_encode(['eventlist' => $eventlist, 'lastupdatetimestamp' => time()]));

	case 'boostedcreature':
		$creature = $db->query("SELECT raceid FROM boosted_creature LIMIT 1")->fetch();
		$boss = $db->query("SELECT raceid FROM boosted_boss LIMIT 1")->fetch();
		die(json_encode([
			'boostedcreature' => true,
			'creatureraceid' => intval($creature['raceid'] ?? 0),
			'bossraceid' => intval($boss['raceid'] ?? 0)
		]));

		case 'login':

		// Crystal Server binds the game port of the `worlds` row of worldId (game.cpp:
		// add<ProtocolGame>(currentWorld->port)), and every character belongs to one world
		// (players.world_id). Hand the client that row: its name, address and port, and only
		// that world's characters. Without a `worlds` table (Canary) config.lua is used as before.
		$worldId = intval($config['lua']['worldId'] ?? 1);
		if ($worldId < 1) {
			$worldId = 1;
		}
		$port = $config['lua']['gameProtocolPort'];
		$worldName = $config['lua']['serverName'];
		$worldIp = $config['lua']['ip'];
		$worldPvp = array_search($config['lua']['worldType'], ['pvp', 'no-pvp', 'pvp-enforced']);
		$byWorld = false;
		if (tableExist('worlds')) {
			$worldRow = $db->query('SELECT `name`, `type`, `ip`, `port` FROM `worlds` WHERE `id` = ' . $worldId)->fetch();
			if ($worldRow) {
				$worldName = $worldRow['name'];
				$worldIp = $worldRow['ip'];
				$port = intval($worldRow['port']);
				// client pvptype: 0 pvp, 1 no-pvp, 2 pvp-enforced (the retro types map to their base)
				$worldPvp = ['pvp' => 0, 'retro-pvp' => 0, 'no-pvp' => 1, 'pvp-enforced' => 2, 'retro-hardcore' => 2][$worldRow['type']] ?? 0;
			}
			$byWorld = fieldExist('world_id', 'players');
		}

		// Viewer logins: intercept "@cast" / "@livestream" before authentication (#153, cast C1).
		// Both descriptors get the same list (bots + human /cast broadcasters); the game server
		// routes the selected name (ProtocolGame::routeViewerLogin). Crystal Server has no
		// built-in livestream, so both descriptors mean this fork's cast.
		$inputEmail_check = $request->email ?? "";
		$inputAccountName_check = $request->accountname ?? "";
		$viewerDescriptor = null;
		foreach (["@cast", "@livestream"] as $descriptor) {
			if ($inputEmail_check === $descriptor || $inputAccountName_check === $descriptor) {
				$viewerDescriptor = $descriptor;
			}
		}
		if ($viewerDescriptor !== null) {
			$castWorld = [
				"id" => 0,
				"name" => $worldName,
				"externaladdress" => $worldIp,
				"externalport" => $port,
				"externaladdressprotected" => $worldIp,
				"externalportprotected" => $port,
				"externaladdressunprotected" => $worldIp,
				"externalportunprotected" => $port,
				"previewstate" => 0,
				"location" => "BRA",
				"anticheatprotection" => false,
				"pvptype" => $worldPvp,
				"istournamentworld" => false,
				"restrictedstore" => false,
				"currenttournamentphase" => 2
			];
			// Show:
			//   (a) real-player broadcasters in cast_broadcasters (our /cast; only with
			//       allowPlayerCast = true, #163 -- with it off the server never writes a human row), and
			//   (b) every bot character (account_id = BOT_ACCOUNT_ID), even when hibernated,
			// of this world only (Crystal: players.world_id).
			// Hibernated bots' cast_broadcasters row is deleted by C++ (bot_engine.cpp::hibernateBot
			// line 2432), but they should still appear in the cast list — selecting one triggers
			// ProtocolGame::botCameraLogin which calls wakeBot synchronously, then
			// the viewer connects to the freshly-woken Player. Stream OFF for hibernated stays
			// correct because the in-memory castBroadcasting flag is set false on hibernate and
			// true on wake.
			//
			// bot_active_players is maintained by bot_engine.cpp (registerBot/unregisterBot
			// at src/creatures/players/bot/bot_engine.cpp:2303,2342) and contains the GUIDs
			// of bots currently loaded into the C++ engine. Using this instead of a raw
			// account_id=65000 filter ensures:
			//   - we only show bots that are actually loaded (not all 997 seeded characters
			//     when botPlayersOnline < total — see data/scripts/lib/bot_system.lua:15)
			//   - independent of the botPlayersShowAsOnline config (separate concern)
			//   - independent of the 10-min players_online update cycle (instant on register)
			//   - hibernated bots are kept (wake-on-click still works via botCameraLogin)
			// Table contract: database/bots/crystal_bots.sql (bot_active_players, part 00_bot_schema), schema.sql
			// (cast_broadcasters).
			$castQuery = Player::where(function ($q) {
				// Inner closure → grouped OR of the two sources
				$q->whereIn("id", function ($sub) {
					$sub->select("player_id")->from("cast_broadcasters");
				})->orWhereIn("id", function ($sub) {
					$sub->select("player_id")->from("bot_active_players");
				});
			});
			if ($byWorld) {
				$castQuery = $castQuery->where("world_id", $worldId);
			}
			$broadcasters = $castQuery
				// notDeleted() chained OUTSIDE the closure so it AND-binds to the full disjunction:
				//   (id IN cast_broadcasters OR id IN bot_active_players) AND deletion = 0
				// MyAAC scopeNotDeleted (system/src/Models/Player.php:72) maps to `WHERE deletion = 0`.
				// The column is `deletion` (BIGINT, 0 = alive), NOT `deleted_at`.
				->notDeleted()
				->selectRaw("id, name, level, sex, vocation, looktype, lookhead, lookbody, looklegs, lookfeet, lookaddons")
				->orderBy("name")
				->get();
			$castCharacters = [];
			$first = true;
			foreach ($broadcasters as $player) {
				$castCharacters[] = [
					"worldid" => 0,
					"name" => $player->name,
					"ismale" => $player->sex === 1,
					"tutorial" => false,
					"level" => $player->level,
					"vocation" => char_vocation_name($player),
					"outfitid" => $player->looktype,
					"headcolor" => $player->lookhead,
					"torsocolor" => $player->lookbody,
					"legscolor" => $player->looklegs,
					"detailcolor" => $player->lookfeet,
					"addonsflags" => $player->lookaddons,
					"ishidden" => false,
					"istournamentparticipant" => false,
					"ismaincharacter" => $first,
					"dailyrewardstate" => 0,
					"remainingdailytournamentplaytime" => 0
				];
				$first = false;
			}
			$castSession = [
				// The part after the newline is the password tail. The game server splits this
				// session key on "\n" (protocolgame.cpp onRecvFirstMessage). For a bot it is
				// compared against castOperatorPassword (may this viewer drive the bot with
				// /cavebot from Cast Chat?). The descriptor the user typed is kept, so the server
				// can route "@cast" and "@livestream" (protocollogin.cpp forwards it the same way).
				// Watching a bot stays unauthenticated: a wrong or absent password just yields an
				// ordinary read-only viewer.
				"sessionkey" => $viewerDescriptor . "\n" . ($request->password ?? ""),
				"lastlogintime" => 0,
				"ispremium" => true,
				"premiumuntil" => time() + 30 * 86400,
				"status" => "active",
				"returnernotification" => false,
				"showrewardnews" => false,
				"isreturner" => false,
				"fpstracking" => false,
				"optiontracking" => false,
				"tournamentticketpurchasestate" => 0,
				"emailcoderequest" => false
			];
			$castPlaydata = ["worlds" => [$castWorld], "characters" => $castCharacters];
			die(json_encode(["session" => $castSession, "playdata" => $castPlaydata]));
		}

		// default world info
		$world = [
			'id' => 0,
			'name' => $worldName,
			'externaladdress' => $worldIp,
			'externalport' => $port,
			'externaladdressprotected' => $worldIp,
			'externalportprotected' => $port,
			'externaladdressunprotected' => $worldIp,
			'externalportunprotected' => $port,
			'previewstate' => 0,
			'location' => 'BRA', // BRA, EUR, USA
			'anticheatprotection' => false,
			'pvptype' => $worldPvp,
			'istournamentworld' => false,
			'restrictedstore' => false,
			'currenttournamentphase' => 2
		];

		$characters = [];

		// #169: strict, trimmed inputs. The old loose `!= false` checks were false for "", so an
		// empty email ran no WHERE at all and ->first() handed back account #1. A blank email AND a
		// blank account name is now refused like any wrong login (same text, rate limiter counted).
		$inputEmail = trim((string)($request->email ?? ''));
		$inputAccountName = trim((string)($request->accountname ?? ''));
		$inputToken = $request->token ?? false;
		$byEmail = $inputEmail !== '';
		$loginErrorText = ($byEmail || $inputAccountName === '' ? 'Email' : 'Account name') . ' or password is not correct.';

		$ip = get_browser_real_ip();
		$limiter = new RateLimit('failed_logins', setting('core.account_login_attempts_limit'), setting('core.account_login_ban_time'));
		$limiter->enabled = setting('core.account_login_ipban_protection');
		$limiter->load();

		$ban_msg = 'A wrong account, password or secret has been entered ' . setting('core.account_login_attempts_limit') . ' times in a row. You are unable to log into your account for the next ' . setting('core.account_login_ban_time') . ' minutes. Please wait.';

		$account = null;
		if ($byEmail) { // login by email
			$account = Account::query()->where('email', $inputEmail)->first();
		}
		else if ($inputAccountName !== '') { // login by account name
			$account = Account::query()->where('name', $inputAccountName)->first();
		}

		if (!$account) {
			$limiter->increment($ip);
			if ($limiter->exceeded($ip)) {
				sendError($ban_msg);
			}

			sendError($loginErrorText);
		}

		$current_password = encrypt((USE_ACCOUNT_SALT ? $account->salt : '') . $request->password);
		if (!$account || $account->password != $current_password) {
			$limiter->increment($ip);
			if ($limiter->exceeded($ip)) {
				sendError($ban_msg);
			}

			sendError($loginErrorText);
		}

		$accountHasSecret = false;
		if (fieldExist('secret', 'accounts')) {
			$accountSecret = $account->secret;
			if ($accountSecret != null && $accountSecret != '') {
				$accountHasSecret = true;
				if ($inputToken === false) {
					$limiter->increment($ip);
					if ($limiter->exceeded($ip)) {
						sendError($ban_msg);
					}
					sendError('Submit a valid two-factor authentication token.', 6);
				} else {
					require_once LIBS . 'rfc6238.php';
					if (TokenAuth6238::verify($accountSecret, $inputToken) !== true) {
						$limiter->increment($ip);
						if ($limiter->exceeded($ip)) {
							sendError($ban_msg);
						}

						sendError('Two-factor authentication failed, token is wrong.', 6);
					}
				}
			}
		}

		$limiter->reset($ip);
		if (setting('core.account_mail_verify') && $account->email_verified !== 1) {
			sendError('You need to verify your account, enter in our site and resend verify e-mail!');
		}

		// common columns
		$columns = 'id, name, level, sex, vocation, looktype, lookhead, lookbody, looklegs, lookfeet, lookaddons';

		if (fieldExist('isreward', 'accounts')) {
			$columns .= ', isreward';
		}

		if (fieldExist('istutorial', 'accounts')) {
			$columns .= ', istutorial';
		}

		$playerQuery = Player::where('account_id', $account->id);
		if ($byWorld) {
			$playerQuery = $playerQuery->where('world_id', $worldId);
		}
		$players = $playerQuery->notDeleted()->selectRaw($columns)->get();
		if($players && $players->count()) {
			$highestLevelId = $players->sortByDesc('experience')->first()->getKey();

			foreach ($players as $player) {
				$characters[] = create_char($player, $highestLevelId);
			}
		}

		if (fieldExist('premdays', 'accounts') && fieldExist('lastday', 'accounts')) {
			$save = false;
			$timeNow = time();
			$premDays = $account->premdays;
			$lastDay = $account->lastday;
			$lastLogin = $lastDay;

			if ($premDays != 0 && $premDays != PHP_INT_MAX) {
				if ($lastDay == 0) {
					$lastDay = $timeNow;
					$save = true;
				} else {
					$days = (int)(($timeNow - $lastDay) / 86400);
					if ($days > 0) {
						if ($days >= $premDays) {
							$premDays = 0;
							$lastDay = 0;
						} else {
							$premDays -= $days;
							$reminder = ($timeNow - $lastDay) % 86400;
							$lastDay = $timeNow - $reminder;
						}

						$save = true;
					}
				}
			} else if ($lastDay != 0) {
				$lastDay = 0;
				$save = true;
			}
			if ($save) {
				$account->premdays = $premDays;
				$account->lastday = $lastDay;
				$account->save();
			}
		}

		$worlds = [$world];
		$playdata = compact('worlds', 'characters');

		$sessionKey = $byEmail ? $inputEmail : $inputAccountName; // email or account name
		$sessionKey .= "\n" . $request->password; // password
		if (!fieldExist('istutorial', 'players')) {
			$sessionKey .= "\n";
		}
		$sessionKey .= ($accountHasSecret && strlen($accountSecret) > 5) ? $inputToken : '';

		// this is workaround to distinguish between TFS 1.x and otservbr
		// TFS 1.x requires the number in session key
		// otservbr requires just login and password
		// so we check for istutorial field which is present in otservbr, and not in TFS
		if (!fieldExist('istutorial', 'players')) {
			$sessionKey .= "\n".floor(time() / 30);
		}

		$session = [
			'sessionkey' => $sessionKey,
			'lastlogintime' => 0,
			'ispremium' => $account->is_premium,
			'premiumuntil' => ($account->premium_days) > 0 ? (time() + ($account->premium_days * 86400)) : 0,
			'status' => 'active', // active, frozen or suspended
			'returnernotification' => false,
			'showrewardnews' => true,
			'isreturner' => true,
			'fpstracking' => false,
			'optiontracking' => false,
			'tournamentticketpurchasestate' => 0,
			'emailcoderequest' => false
		];
		die(json_encode(compact('session', 'playdata')));

	default:
		sendError("Unrecognized event {$action}.");
	break;
}

function create_char($player, $highestLevelId) {
	return [
		'worldid' => 0,
		'name' => $player->name,
		'ismale' => $player->sex === 1,
		'tutorial' => isset($player->istutorial) && $player->istutorial,
		'level' => $player->level,
		'vocation' => char_vocation_name($player),
		'outfitid' => $player->looktype,
		'headcolor' => $player->lookhead,
		'torsocolor' => $player->lookbody,
		'legscolor' => $player->looklegs,
		'detailcolor' => $player->lookfeet,
		'addonsflags' => $player->lookaddons,
		'ishidden' => $player->is_deleted,
		'istournamentparticipant' => false,
		'ismaincharacter' => $highestLevelId === $player->getKey(),
		'dailyrewardstate' => $player->isreward ?? 0,
		'remainingdailytournamentplaytime' => 0
	];
}
