// TerrainPicker: in-game menu for TangerineTrees. Needs a config with Core\Hud.cs (LastHope).
//
//   alt t         open or close (closing saves your settings)
//   up, down      choose a line
//   left, right   change it; the terrain behind the menu changes as you go
//
// The arrow keys only belong to the menu while it is open. The keys to open the menu, switch
// the remaster on or off and step through presets can also be set in Options, under the binds.

$TerrainPicker::KeyMod = "alt";
$TerrainPicker::Key = "t";

$TerrainPicker::W = 392;
$TerrainPicker::H = 254;

// label, TangerineTrees::Get key, step, lowest, highest, setter (empty for the special rows)
$TerrainPicker::Rows = 0;
function TerrainPicker::Row(%label, %key, %step, %min, %max, %set) {
	%i = $TerrainPicker::Rows;
	$TerrainPicker::Label[%i] = %label;
	$TerrainPicker::Get[%i] = %key;
	$TerrainPicker::Step[%i] = %step;
	$TerrainPicker::Min[%i] = %min;
	$TerrainPicker::Max[%i] = %max;
	$TerrainPicker::Set[%i] = %set;
	$TerrainPicker::Rows++;
}
TerrainPicker::Row("Terrain remaster", "enabled", 1, 0, 1, "");
TerrainPicker::Row("Preset", "preset", 1, 0, 0, "");
TerrainPicker::Row("Picmip", "picmip", 0.5, 0, 9, "SetPicmip");
TerrainPicker::Row("Saturation", "saturation", 0.1, 0, 2, "SetSaturation");
TerrainPicker::Row("Shadow lift", "shadowlift", 0.05, 0, 1, "SetShadowLift");
TerrainPicker::Row("Valley shading", "occlusion", 0.05, 0, 2, "SetOcclusion");
TerrainPicker::Row("Sky colour fog", "skyblend", 0.05, 0, 1, "SetSkyBlend");
TerrainPicker::Row("Near mist", "atmofog", 0.05, 0, 2, "SetAtmoFog");
TerrainPicker::Row("Haze bank", "mist", 1, 0, 1, "SetMist");
TerrainPicker::Row("Anisotropy", "aniso", 0, 1, 16, "");
TerrainPicker::Row("Ground detail", "detail", 0.05, 0, 2, "SetDetail");
TerrainPicker::Row("Normal maps", "normals", 0.05, 0, 2, "SetNormals");
TerrainPicker::Row("Lighting", "lighting", 0.05, 0, 2, "SetLighting");
TerrainPicker::Row("Slope facets", "facets", 0.05, 0, 2, "SetFacets");
TerrainPicker::Row("Square grid", "polygrid", 0.05, 0, 2, "SetPolyGrid");

function TerrainPicker::Text(%i) {
	%key = $TerrainPicker::Get[%i];
	%v = TangerineTrees::Get(%key);
	if (%key == "enabled" || %key == "mist") {
		if (%v == 1)
			return "on";
		return "off";
	}
	if (%key == "preset")
		return TangerineTrees::Get("presetname") @ "  (" @ %v @ " of " @ TangerineTrees::Get("presetcount") @ ")";
	if (%key == "picmip") {
		if (%v == 0)
			return "off";
		return %v;
	}
	if (%key == "aniso")
		return %v @ "x";
	return floor(%v * 100 + 0.5) @ " percent";
}

function TerrainPicker::Draw() {
	%labels = "";
	%values = "";
	for (%i = 0; %i < $TerrainPicker::Rows; %i++) {
		%font = "<f1>";
		if (%i == $TerrainPicker::Line)
			%font = "<f2>";
		%labels = %labels @ %font @ $TerrainPicker::Label[%i] @ "\n";
		%values = %values @ %font @ TerrainPicker::Text(%i) @ "\n";
	}
	Control::setValue("TerrainPicker::Labels", %labels);
	Control::setValue("TerrainPicker::Values", %values);
}

function TerrainPicker::Move(%by) {
	$TerrainPicker::Line += %by;
	if ($TerrainPicker::Line < 0)
		$TerrainPicker::Line = $TerrainPicker::Rows - 1;
	if ($TerrainPicker::Line >= $TerrainPicker::Rows)
		$TerrainPicker::Line = 0;
	TerrainPicker::Draw();
}

function TerrainPicker::Change(%by) {
	%i = $TerrainPicker::Line;
	%key = $TerrainPicker::Get[%i];
	%v = TangerineTrees::Get(%key);
	if (%key == "enabled") {
		TangerineTrees::Toggle();
	} else if (%key == "preset") {
		%count = TangerineTrees::Get("presetcount");
		%v += %by;
		if (%v < 1)
			%v = %count;
		if (%v > %count)
			%v = 1;
		TangerineTrees::Preset(%v);
	} else if (%key == "aniso") {
		// 1, 2, 4, 8, 16
		if (%by > 0 && %v < 16)
			TangerineTrees::SetAniso(%v * 2);
		if (%by < 0 && %v > 1)
			TangerineTrees::SetAniso(floor(%v / 2));
	} else {
		%v += %by * $TerrainPicker::Step[%i];
		if (%v < $TerrainPicker::Min[%i])
			%v = $TerrainPicker::Min[%i];
		if (%v > $TerrainPicker::Max[%i])
			%v = $TerrainPicker::Max[%i];
		eval("TangerineTrees::" @ $TerrainPicker::Set[%i] @ "(" @ %v @ ");");
	}
	TerrainPicker::Draw();
}

function TerrainPicker::Open() {
	if ($TerrainPicker::KeysPushed)
		return;
	// Both menus use the arrow keys, so only one is open at a time.
	if ($SkyPicker::KeysPushed)
		SkyPicker::Close();
	$TerrainPicker::KeysPushed = true;
	// Until the HUD has been moved, place it in the middle of the screen. Hud.cs saves every HUD's
	// position whenever the play screen closes, so an unmoved one is saved at the top left corner.
	%saved = $pref::hudPositions["TerrainPicker::Hud"];
	if (%saved == "" || String::findSubStr(%saved, "0 0||") == 0) {
		// The HUD places itself from fracPos, a fraction of the space left around it.
		%size = Control::getExtent("playGui");
		%handle = $Hud::Huds["TerrainPicker::Hud"];
		%handle.position = floor((getWord(%size, 0) - $TerrainPicker::W) / 2) @ " " @ floor((getWord(%size, 1) - $TerrainPicker::H) / 2);
		%handle.fracPos = "0.5 0.5 0";
	}
	pushActionMap("terrainpicker.sae");
	Control::setVisible("TerrainPicker::Hud", true);
	TerrainPicker::Draw();
}

function TerrainPicker::Close() {
	if (!$TerrainPicker::KeysPushed)
		return;
	$TerrainPicker::KeysPushed = false;
	popActionMap("terrainpicker.sae");
	Control::setVisible("TerrainPicker::Hud", false);
	TangerineTrees::Save();
}

function TerrainPicker::Toggle() {
	if ($TerrainPicker::KeysPushed)
		TerrainPicker::Close();
	else if ($TangerineTrees::Loaded != "True")
		echo("TerrainPicker: TangerineTrees.dll is not loaded.");
	else
		TerrainPicker::Open();
}

function TerrainPicker::NextPreset() {
	if ($TangerineTrees::Loaded != "True")
		return;
	TangerineTrees::NextPreset();
	if ($TerrainPicker::KeysPushed)
		TerrainPicker::Draw();
}

function TerrainPicker::onConnected() {
	if (!$TerrainPicker::TogglePushed) {
		pushActionMap("terrainpickerToggle.sae");
		$TerrainPicker::TogglePushed = true;
	}
}

function TerrainPicker::onLeaveServer() {
	TerrainPicker::Close();
	if ($TerrainPicker::TogglePushed) {
		popActionMap("terrainpickerToggle.sae");
		$TerrainPicker::TogglePushed = false;
	}
}

function TerrainPicker::Wake() {}

function TerrainPicker::Init() {
	if ($TerrainPicker::Ready)
		return;
	$TerrainPicker::Ready = true;
	$TerrainPicker::Line = 0;
	Hud::New::Shaded("TerrainPicker::Hud", 0, 0, $TerrainPicker::W, $TerrainPicker::H, TerrainPicker::Wake, TerrainPicker::Close);
	Control::setVisible("TerrainPicker::Hud", false);
	newObject("TerrainPicker::Labels", FearGuiFormattedText, 8, 6, 140, $TerrainPicker::H - 6);
	newObject("TerrainPicker::Values", FearGuiFormattedText, 152, 6, $TerrainPicker::W - 156, $TerrainPicker::H - 6);
	Hud::Add("TerrainPicker::Hud", "TerrainPicker::Labels");
	Hud::Add("TerrainPicker::Hud", "TerrainPicker::Values");

	// Own maps: newActionMap clears an existing map, so never reuse playMap.sae.
	newActionMap("terrainpickerToggle.sae");
	bindCommand(keyboard0, make, $TerrainPicker::KeyMod, $TerrainPicker::Key, TO, "TerrainPicker::Toggle();");
	newActionMap("terrainpicker.sae");
	bindCommand(keyboard0, make, "up", TO, "TerrainPicker::Move(-1);");
	bindCommand(keyboard0, make, "down", TO, "TerrainPicker::Move(1);");
	bindCommand(keyboard0, make, "left", TO, "TerrainPicker::Change(-1);");
	bindCommand(keyboard0, make, "right", TO, "TerrainPicker::Change(1);");
	Event::Attach(eventConnected, TerrainPicker::onConnected);
	Event::Attach(eventLeaveServer, TerrainPicker::onLeaveServer);
}

// Entries in Options > binds, which players can set to any key.
function TerrainPicker::BindInit()
  after GameBinds::Init {
	$GameBinds::CurrentMapHandle = GameBinds::GetActionMap2("actionMap.sae");
	$GameBinds::CurrentMap = "actionMap.sae";
	GameBinds::addBindCommand("Terrain menu", "TerrainPicker::Toggle();");
	GameBinds::addBindCommand("Terrain remaster on/off", "TangerineTrees::Toggle();");
	GameBinds::addBindCommand("Next terrain preset", "TerrainPicker::NextPreset();");
}

TerrainPicker::Init();
