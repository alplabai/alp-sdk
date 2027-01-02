{ Host stand-in for the part of the Altium scripting API that
  tools/altium/export_e1m_pinmap.pas uses, so that script can be compiled with
  Free Pascal and run on made-up projects.  Driven by
  tests/scripts/test_altium_export.py:

    harness <scenario file> <output base> <variant answer, or @default>

  Scenario lines (tab separated):
    PART     designator  comment  unique id  pin number  parameter value
    VARIANT  name
    VAR      designator  kind  unique id        (belongs to the last VARIANT)
    CURRENT  variant name }
Program harness;

{$mode delphi}{$H+}

Uses SysUtils, Classes;

Const
    eVariation_NotFitted = 1;

Type
    IParameter = Class
        DM_Name, DM_Value : String;
    End;

    IPin = Class
        DM_FlattenedNetName, DM_PinNumber, DM_PinName : String;
    End;

    IComponent = Class
        DM_PhysicalDesignator, DM_Comment, DM_UniqueId : String;
        Pin   : IPin;
        Param : IParameter;
        Function DM_PinCount : Integer;
        Function DM_Pins(n : Integer) : IPin;
        Function DM_ParameterCount : Integer;
        Function DM_Parameters(n : Integer) : IParameter;
    End;

    IComponentVariation = Class
        DM_PhysicalDesignator, DM_UniqueId : String;
        DM_VariationKind : Integer;
    End;

    IProjectVariant = Class
        DM_Description : String;
        Items : TList;
        Function DM_VariationCount : Integer;
        Function DM_Variations(n : Integer) : IComponentVariation;
    End;

    IDocument = Class
        Items : TList;
        Function DM_ComponentCount : Integer;
        Function DM_Components(n : Integer) : IComponent;
    End;

    IProject = Class
        DM_DocumentFlattened     : IDocument;
        DM_CurrentProjectVariant : IProjectVariant;
        DM_ProjectFullPath       : String;
        Items : TList;
        Procedure DM_Compile;
        Function DM_ProjectVariantCount : Integer;
        Function DM_ProjectVariants(n : Integer) : IProjectVariant;
    End;

    IWorkspace = Class
        DM_FocusedProject : IProject;
    End;

Function IComponent.DM_PinCount : Integer; Begin Result := 1; End;
Function IComponent.DM_Pins(n : Integer) : IPin; Begin Result := Pin; End;
Function IComponent.DM_ParameterCount : Integer; Begin Result := 1; End;
Function IComponent.DM_Parameters(n : Integer) : IParameter; Begin Result := Param; End;
Function IProjectVariant.DM_VariationCount : Integer; Begin Result := Items.Count; End;
Function IProjectVariant.DM_Variations(n : Integer) : IComponentVariation;
Begin Result := IComponentVariation(Items[n]); End;
Function IDocument.DM_ComponentCount : Integer; Begin Result := Items.Count; End;
Function IDocument.DM_Components(n : Integer) : IComponent; Begin Result := IComponent(Items[n]); End;
Procedure IProject.DM_Compile; Begin End;
Function IProject.DM_ProjectVariantCount : Integer; Begin Result := Items.Count; End;
Function IProject.DM_ProjectVariants(n : Integer) : IProjectVariant;
Begin Result := IProjectVariant(Items[n]); End;

Var
    Workspace : IWorkspace;
    Prompts   : Integer;

Function GetWorkspace : IWorkspace;
Begin
    Result := Workspace;
End;

Procedure ShowMessage(S : String);
Begin
    WriteLn(S);
End;

{ The script asks for the output base first, then for the variant. }
Function InputBox(Caption, Prompt, Default : String) : String;
Begin
    Prompts := Prompts + 1;
    If Prompts = 1 Then Result := ParamStr(2)
    Else If ParamStr(3) = '@default' Then Result := Default
    Else Result := ParamStr(3);
End;

{$I export_e1m_pinmap.pas}

Function Field(S : String; n : Integer) : String;
Var
    p : Integer;
Begin
    While n > 0 Do
    Begin
        p := Pos(#9, S);
        If p = 0 Then S := '' Else Delete(S, 1, p);
        n := n - 1;
    End;
    p := Pos(#9, S);
    If p > 0 Then S := Copy(S, 1, p - 1);
    Result := S;
End;

Procedure LoadScenario(FileName : String);
Var
    lines : TStringList;
    Prj   : IProject;
    Comp  : IComponent;
    Vnt   : IProjectVariant;
    Vtn   : IComponentVariation;
    n, v  : Integer;
    kind  : String;
Begin
    Prj := IProject.Create;
    Prj.Items := TList.Create;
    Prj.DM_ProjectFullPath := FileName;
    Prj.DM_DocumentFlattened := IDocument.Create;
    Prj.DM_DocumentFlattened.Items := TList.Create;
    Workspace := IWorkspace.Create;
    Workspace.DM_FocusedProject := Prj;
    Vnt := Nil;
    lines := TStringList.Create;
    lines.LoadFromFile(FileName);
    For n := 0 To lines.Count - 1 Do
    Begin
        kind := Field(lines[n], 0);
        If kind = 'PART' Then
        Begin
            Comp := IComponent.Create;
            Comp.DM_PhysicalDesignator := Field(lines[n], 1);
            Comp.DM_Comment := Field(lines[n], 2);
            Comp.DM_UniqueId := Field(lines[n], 3);
            Comp.Pin := IPin.Create;
            Comp.Pin.DM_FlattenedNetName := 'NET';
            Comp.Pin.DM_PinNumber := Field(lines[n], 4);
            Comp.Pin.DM_PinName := 'PIN';
            Comp.Param := IParameter.Create;
            Comp.Param.DM_Name := 'Value';
            Comp.Param.DM_Value := Field(lines[n], 5);
            Prj.DM_DocumentFlattened.Items.Add(Comp);
        End
        Else If kind = 'VARIANT' Then
        Begin
            Vnt := IProjectVariant.Create;
            Vnt.DM_Description := Field(lines[n], 1);
            Vnt.Items := TList.Create;
            Prj.Items.Add(Vnt);
        End
        Else If kind = 'VAR' Then
        Begin
            Vtn := IComponentVariation.Create;
            Vtn.DM_PhysicalDesignator := Field(lines[n], 1);
            Vtn.DM_VariationKind := StrToInt(Field(lines[n], 2));
            Vtn.DM_UniqueId := Field(lines[n], 3);
            Vnt.Items.Add(Vtn);
        End
        Else If kind = 'CURRENT' Then
            For v := 0 To Prj.DM_ProjectVariantCount - 1 Do
                If Prj.DM_ProjectVariants(v).DM_Description = Field(lines[n], 1) Then
                    Prj.DM_CurrentProjectVariant := Prj.DM_ProjectVariants(v);
    End;
    lines.Free;
End;

Begin
    LoadScenario(ParamStr(1));
    ExportAll;
End.
