#
# RAW payloads (SecParti.cfg + AB849 panel XMLs)
#

  FILE FREEFORM = A1E235DE-E825-4591-9623-C43175811826 {
    SECTION UI = "SecParti.cfg"
    SECTION RAW = Binaries/pista/RawFiles/SecParti.cfg
  }

  FILE FREEFORM = 21E9BDD9-6C3F-4F10-84A5-BBEC322741F1 {
    SECTION UI = "uefipil.cfg"
    SECTION RAW = Binaries/pista/RawFiles/uefipil.cfg
  }

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  FILE FREEFORM = 743E442E-2142-52DA-8EDC-8401CA13B59A {
    SECTION UI = "Panel_AB849_P_1_A0022_dsc_cmd.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_1_A0022_dsc_cmd.xml
  }

  FILE FREEFORM = AC7413DB-A092-5C06-9AAC-A598D1C72FA6 {
    SECTION UI = "Panel_AB849_P_1_A0022_dsc_cmd_bigdc.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_1_A0022_dsc_cmd_bigdc.xml
  }

  FILE FREEFORM = 048E32B5-165A-5921-8EE3-440717260AC2 {
    SECTION UI = "Panel_AB849_P_1_A0022_dsc_cmd_smalldc.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_1_A0022_dsc_cmd_smalldc.xml
  }

  FILE FREEFORM = 59528E7D-CFB6-5836-BD0E-A39208D518B9 {
    SECTION UI = "Panel_AB849_P_1_A0022_dsc_cmd_t0evt.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_1_A0022_dsc_cmd_t0evt.xml
  }

  FILE FREEFORM = 5D27794F-5535-55AB-9048-B3994F24C9B6 {
    SECTION UI = "Panel_AB849_P_3_dsc_cmd.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_3_dsc_cmd.xml
  }

  FILE FREEFORM = 4C2AB842-161E-5C78-B418-54E230684771 {
    SECTION UI = "Panel_AB849_P_3_dsc_cmd_dvt.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_3_dsc_cmd_dvt.xml
  }

  FILE FREEFORM = 832EAC4B-630A-53C9-B5DD-27A9FDC1649F {
    SECTION UI = "Panel_AB849_P_3_dsc_cmd_evt.xml"
    SECTION RAW = Binaries/pista/RawFiles/Panel_AB849_P_3_dsc_cmd_evt.xml
  }
!endif
