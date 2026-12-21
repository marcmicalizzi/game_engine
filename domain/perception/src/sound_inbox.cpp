#include <domain/perception/sound_inbox.h>

namespace engine::perception {

void SoundInbox::attach(events::EventBus& bus) {
  type_ = bus.register_type<Sound>();
  const u16 types[] = {type_.index};
  events::SubscriberDesc desc;
  desc.name = "perception.hearing";
  desc.context = this;
  desc.types = types;
  desc.handle = &SoundInbox::handle;
  bus.subscribe(desc);
}

void SoundInbox::handle(void* context, const events::Event& event, events::Emitter&) {
  SoundInbox& inbox = *static_cast<SoundInbox*>(context);
  inbox.sounds_.push_back(event.as(inbox.type_));
}

}  // namespace engine::perception
