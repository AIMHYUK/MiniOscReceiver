using UnrealBuildTool;

public class MiniOscReceiverTarget : TargetRules
{
	public MiniOscReceiverTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.V5;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_6;
		ExtraModuleNames.Add("MiniOscReceiver");
	}
}
