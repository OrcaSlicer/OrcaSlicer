#ifndef slic3r_GUI_RADIOBOX_hpp_
#define slic3r_GUI_RADIOBOX_hpp_

#include "ScalableBitmap.hpp"

#include <wx/tglbtn.h>

namespace Slic3r { 
namespace GUI {

class RadioBox : public wxBitmapToggleButton
{
public:
    RadioBox(wxWindow *parent);

public:
    void SetValue(bool value) override;
	bool GetValue() const override;
    void Rescale();
    bool Disable() { 
        return wxBitmapToggleButton::Disable(); 
    }
    bool Enable(bool enable = true) { 
        return wxBitmapToggleButton::Enable(enable); 
    }

private:
    void update();

private:
    ScalableBitmap m_on;
    ScalableBitmap m_off;
};

}}



#endif // !slic3r_GUI_CheckBox_hpp_
